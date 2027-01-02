#include "vnc_frame.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jetkvm_memory_policy.h"
#include "rfb_tiles.h"
#include "sdkconfig.h"
#include "webrtc_viewer.h"

#define DATA_OFFSET 64U
#define DATA_BYTES CONFIG_WEBRTC_TRANSPORT_MAX_AU_BYTES
#define TILES_MAX (((1920U + RFB_TILE_SIZE - 1U) / RFB_TILE_SIZE) * \
                   ((1200U + RFB_TILE_SIZE - 1U) / RFB_TILE_SIZE))
/* The encode task holds a capture buffer for this long at most, and the
 * tiles that are left wait for the next frame. */
#define TILES_BUDGET_US 40000
#define PLACEHOLDER_BACKGROUND 0x111317U
#define PLACEHOLDER_FOREGROUND 0xa1a7b3U
#define GLYPH_COLUMNS 5U
#define GLYPH_ROWS 7U

_Static_assert(DATA_OFFSET >= RFB_FRAME_HEADER_MAX, "the header goes in front of the data");
_Static_assert(DATA_BYTES >= RFB_UPDATE_HEADER_BYTES + RFB_TILE_MAX_BYTES,
               "one tile fits in any form");
_Static_assert(DATA_BYTES <= RFB_TIGHT_MAX_BYTES, "a JPEG fits a Tight rectangle");

typedef struct {
    uint32_t rgb[RFB_TILE_PIXELS];
    uint32_t hashes[TILES_MAX];
    bool known[TILES_MAX];
    rfb_palette_t palette;
    uint8_t bytes[DATA_OFFSET + DATA_BYTES];
} memory_t;

typedef enum { EMPTY = 0, FILLING, FULL, SENDING } state_t;

static const char *TAG = "vnc";
static StaticSemaphore_t s_lock_memory;
static SemaphoreHandle_t s_lock;
static void (*s_wake)(void);

static struct {
    memory_t *memory;
    state_t state;
    bool requested;
    bool unsupported;
    bool stale;
    bool refresh;
    rfb_mode_t mode;
    rfb_pixel_format_t format;
    bool zrle;
    /* For the ZRLE stream of the connection, and as it was before the
     * picture, which can be dropped. */
    bool zlib_started;
    bool zlib_before;
    size_t start;
    size_t size;
    uint16_t width;
    uint16_t height;
    size_t jpeg_size;
    uint16_t tiles_width;
    uint16_t tiles_height;
    unsigned next_tile;
} s_frame;

static void lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

static void drop_locked(void)
{
    s_frame.state = EMPTY;
    s_frame.zlib_started = s_frame.zlib_before;
    s_frame.refresh = true;
}

static void finish(size_t start, size_t size, uint16_t width, uint16_t height,
                   size_t jpeg_size)
{
    lock();
    if (s_frame.stale) {
        drop_locked();
    } else if (size == 0U) {
        s_frame.state = EMPTY;
    } else {
        s_frame.start = start;
        s_frame.size = size;
        s_frame.width = width;
        s_frame.height = height;
        s_frame.jpeg_size = jpeg_size;
        s_frame.state = FULL;
    }
    const bool wake = s_frame.state == FULL;
    unlock();
    if (wake) {
        s_wake();
    }
}

static bool begin_locked(void)
{
    if (s_frame.memory == NULL || s_frame.state != EMPTY) {
        return false;
    }
    s_frame.state = FILLING;
    s_frame.stale = false;
    s_frame.zlib_before = s_frame.zlib_started;
    return true;
}

static bool viewer_ready(void *ctx)
{
    (void)ctx;
    lock();
    const bool ready = s_frame.memory != NULL && s_frame.requested && s_frame.state == EMPTY;
    unlock();
    return ready;
}

static bool viewer_frame(const webrtc_viewer_frame_t *frame, void *ctx)
{
    (void)ctx;
    lock();
    if (s_frame.mode != (frame->jpeg ? RFB_MODE_JPEG : RFB_MODE_H264)) {
        const bool unsupported = !frame->jpeg && !s_frame.unsupported;
        s_frame.unsupported |= unsupported;
        unlock();
        if (unsupported) {
            s_wake();
        }
        return true;
    }
    if (!s_frame.requested || frame->size > DATA_BYTES || !begin_locked()) {
        unlock();
        return false;
    }
    s_frame.unsupported = false;
    uint8_t *const data = s_frame.memory->bytes + DATA_OFFSET;
    const bool unchanged = frame->jpeg && !s_frame.refresh &&
        s_frame.jpeg_size == frame->size && s_frame.width == frame->width &&
        s_frame.height == frame->height;
    s_frame.refresh = false;
    s_frame.tiles_width = 0;
    unlock();

    if (unchanged && memcmp(data, frame->data, frame->size) == 0) {
        finish(0, 0, 0, 0, 0);
        return true;
    }
    memcpy(data, frame->data, frame->size);
    uint8_t header[RFB_FRAME_HEADER_MAX];
    const size_t header_size = frame->jpeg ?
        rfb_put_jpeg_header(header, frame->width, frame->height, frame->size) :
        rfb_put_h264_header(header, frame->width, frame->height, frame->size,
                            frame->stream_start);
    memcpy(data - header_size, header, header_size);
    finish(DATA_OFFSET - header_size, header_size + frame->size, frame->width,
           frame->height, frame->jpeg ? frame->size : 0U);
    return true;
}

static unsigned tile_columns(uint16_t width)
{
    return (width + RFB_TILE_SIZE - 1U) / RFB_TILE_SIZE;
}

unsigned vnc_frame_tiles(uint16_t width, uint16_t height)
{
    return tile_columns(width) * ((height + RFB_TILE_SIZE - 1U) / RFB_TILE_SIZE);
}

typedef struct {
    unsigned x;
    unsigned y;
    unsigned width;
    unsigned height;
} tile_t;

static tile_t tile_at(unsigned index, uint16_t width, uint16_t height)
{
    const unsigned columns = tile_columns(width);
    const unsigned x = index % columns * RFB_TILE_SIZE;
    const unsigned y = index / columns * RFB_TILE_SIZE;
    return (tile_t) {
        .x = x,
        .y = y,
        .width = width - x < RFB_TILE_SIZE ? width - x : RFB_TILE_SIZE,
        .height = height - y < RFB_TILE_SIZE ? height - y : RFB_TILE_SIZE,
    };
}

static size_t append_tile(memory_t *memory, const tile_t *tile, size_t size)
{
    return size + rfb_tile_encode(memory->rgb, tile->x, tile->y, tile->width, tile->height,
                                  &s_frame.format, s_frame.zrle, &s_frame.zlib_started,
                                  &memory->palette, memory->bytes + size);
}

static void viewer_pixels(const webrtc_viewer_pixels_t *pixels, void *ctx)
{
    (void)ctx;
    const unsigned tiles = vnc_frame_tiles(pixels->width, pixels->height);
    lock();
    if (!s_frame.requested || s_frame.mode == RFB_MODE_H264 || tiles > TILES_MAX ||
        !begin_locked()) {
        unlock();
        return;
    }
    s_frame.unsupported = false;
    memory_t *const memory = s_frame.memory;
    if (s_frame.refresh || s_frame.tiles_width != pixels->width ||
        s_frame.tiles_height != pixels->height) {
        s_frame.refresh = false;
        s_frame.tiles_width = pixels->width;
        s_frame.tiles_height = pixels->height;
        s_frame.next_tile = 0;
        memset(memory->known, 0, sizeof(memory->known));
    }
    unlock();

    const int64_t deadline_us = esp_timer_get_time() + TILES_BUDGET_US;
    size_t size = RFB_UPDATE_HEADER_BYTES;
    uint16_t rectangles = 0;
    for (unsigned scanned = 0; scanned < tiles; ++scanned) {
        if (sizeof(memory->bytes) - size < RFB_TILE_MAX_BYTES ||
            esp_timer_get_time() >= deadline_us) {
            break;
        }
        const unsigned index = s_frame.next_tile;
        const tile_t tile = tile_at(index, pixels->width, pixels->height);
        s_frame.next_tile = (index + 1U) % tiles;
        const uint32_t hash = rfb_tile_hash(pixels->data, pixels->stride, tile.x, tile.y,
                                            tile.width, tile.height);
        if (memory->known[index] && memory->hashes[index] == hash) {
            continue;
        }
        memory->known[index] = true;
        memory->hashes[index] = hash;
        rfb_tile_rgb(pixels->data, pixels->stride, tile.x, tile.y, tile.width, tile.height,
                     memory->rgb);
        size = append_tile(memory, &tile, size);
        ++rectangles;
    }
    rfb_put_update(memory->bytes, rectangles);
    if (rectangles == 0U) {
        /* A scan can take longer than a frame, and the encode task has a
         * higher priority on the same core. Without a pause, a still screen
         * keeps the server task from running. */
        vnc_frame_request(false);
    }
    finish(0, rectangles != 0U ? size : 0U, pixels->width, pixels->height, 0);
    if (rectangles == 0U) {
        s_wake();
    }
}

typedef struct {
    char character;
    uint8_t rows[GLYPH_ROWS];
} glyph_t;

static const glyph_t s_glyphs[] = {
    {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c}},
    {'2', {0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f}},
    {'4', {0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02}},
    {'6', {0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e}},
    {'A', {0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}},
    {'D', {0x1e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1e}},
    {'E', {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f}},
    {'G', {0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0e}},
    {'H', {0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}},
    {'I', {0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}},
    {'S', {0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04}},
};

static bool glyph_dot(char character, unsigned column, unsigned row)
{
    for (size_t i = 0; i < sizeof(s_glyphs) / sizeof(s_glyphs[0]); ++i) {
        if (s_glyphs[i].character == character) {
            return (s_glyphs[i].rows[row] >> (GLYPH_COLUMNS - 1U - column) & 1U) != 0U;
        }
    }
    return false;
}

static void draw_placeholder(const char *text, const tile_t *tile, uint16_t width,
                             uint16_t height, uint32_t *rgb)
{
    const unsigned cells = (unsigned)strlen(text) * (GLYPH_COLUMNS + 1U) - 1U;
    const unsigned scale = width / (cells * 4U) != 0U ? width / (cells * 4U) : 1U;
    const int left = ((int)width - (int)(cells * scale)) / 2;
    const int top = ((int)height - (int)(GLYPH_ROWS * scale)) / 2;
    for (unsigned row = 0; row < tile->height; ++row) {
        const int dy = (int)(tile->y + row) - top;
        for (unsigned column = 0; column < tile->width; ++column) {
            const int dx = (int)(tile->x + column) - left;
            bool dot = false;
            if (dx >= 0 && dy >= 0 && (unsigned)dx < cells * scale &&
                (unsigned)dy < GLYPH_ROWS * scale) {
                const unsigned cell = (unsigned)dx / scale;
                dot = cell % (GLYPH_COLUMNS + 1U) < GLYPH_COLUMNS &&
                      glyph_dot(text[cell / (GLYPH_COLUMNS + 1U)],
                                cell % (GLYPH_COLUMNS + 1U), (unsigned)dy / scale);
            }
            *rgb++ = dot ? PLACEHOLDER_FOREGROUND : PLACEHOLDER_BACKGROUND;
        }
    }
}

bool vnc_frame_placeholder(vnc_placeholder_t kind, uint16_t width, uint16_t height,
                           unsigned *next)
{
    const char *text = kind == VNC_PLACEHOLDER_NO_SIGNAL ? "NO SIGNAL" : "VIDEO NEEDS H.264";
    lock();
    const bool begun = begin_locked();
    unlock();
    if (!begun) {
        return false;
    }
    memory_t *const memory = s_frame.memory;
    const unsigned tiles = vnc_frame_tiles(width, height);
    size_t size = RFB_UPDATE_HEADER_BYTES;
    uint16_t rectangles = 0;
    while (*next < tiles && sizeof(memory->bytes) - size >= RFB_TILE_MAX_BYTES) {
        const tile_t tile = tile_at(*next, width, height);
        draw_placeholder(text, &tile, width, height, memory->rgb);
        size = append_tile(memory, &tile, size);
        ++rectangles;
        ++*next;
    }
    rfb_put_update(memory->bytes, rectangles);
    lock();
    s_frame.refresh = true;
    unlock();
    finish(0, size, width, height, 0);
    return true;
}

esp_err_t vnc_frame_init(void (*wake)(void))
{
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_memory);
    s_wake = wake;
    webrtc_viewer_set_callbacks(&(webrtc_viewer_callbacks_t) {
        .ready = viewer_ready,
        .frame = viewer_frame,
        .pixels = viewer_pixels,
    });
    return ESP_OK;
}

esp_err_t vnc_frame_open(void)
{
    jetkvm_memory_policy_reservation_t ticket = {0};
    if (!jetkvm_memory_policy_wait_reserve_psram("vnc", sizeof(memory_t), &ticket)) {
        ESP_LOGW(TAG, "no memory for the picture");
        return ESP_ERR_NO_MEM;
    }
    memory_t *const memory = heap_caps_malloc(sizeof(*memory), MALLOC_CAP_SPIRAM);
    jetkvm_memory_policy_release(&ticket);
    if (memory == NULL) {
        return ESP_ERR_NO_MEM;
    }
    lock();
    memset(&s_frame, 0, sizeof(s_frame));
    s_frame.memory = memory;
    s_frame.refresh = true;
    unlock();
    return ESP_OK;
}

void vnc_frame_close(void)
{
    lock();
    while (s_frame.state == FILLING) {
        unlock();
        vTaskDelay(1);
        lock();
    }
    memory_t *const memory = s_frame.memory;
    memset(&s_frame, 0, sizeof(s_frame));
    unlock();
    heap_caps_free(memory);
}

void vnc_frame_configure(rfb_mode_t mode, const rfb_pixel_format_t *format, bool zrle)
{
    lock();
    /* Later H.264 pictures refer to the one that waits. */
    if (mode == RFB_MODE_H264 && s_frame.mode == RFB_MODE_H264) {
        s_frame.format = *format;
        s_frame.zrle = zrle;
        unlock();
        return;
    }
    while (s_frame.state == FILLING) {
        s_frame.stale = true;
        unlock();
        vTaskDelay(1);
        lock();
    }
    if (s_frame.state == FULL) {
        drop_locked();
    }
    s_frame.mode = mode;
    s_frame.format = *format;
    s_frame.zrle = zrle;
    s_frame.unsupported = false;
    s_frame.refresh = true;
    unlock();
}

void vnc_frame_request(bool requested)
{
    lock();
    const bool wake = requested && !s_frame.requested;
    s_frame.requested = requested;
    unlock();
    if (wake) {
        webrtc_viewer_wake();
    }
}

void vnc_frame_refresh(void)
{
    lock();
    s_frame.refresh = true;
    unlock();
}

bool vnc_frame_take(vnc_update_t *update)
{
    lock();
    const bool full = s_frame.state == FULL;
    if (full) {
        *update = (vnc_update_t) {
            .data = s_frame.memory->bytes + s_frame.start,
            .size = s_frame.size,
            .width = s_frame.width,
            .height = s_frame.height,
        };
    }
    unlock();
    return full;
}

void vnc_frame_sending(void)
{
    lock();
    s_frame.state = SENDING;
    unlock();
}

void vnc_frame_done(void)
{
    lock();
    s_frame.state = EMPTY;
    unlock();
}

bool vnc_frame_unsupported(void)
{
    lock();
    const bool unsupported = s_frame.unsupported;
    unlock();
    return unsupported;
}
