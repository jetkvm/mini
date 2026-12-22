#include "jetkvm_camera.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jetkvm_memory_policy.h"
#include "tusb.h"

#define TASK_STACK_BYTES (8 * 1024)
/* TinyUSB has no callback for the streaming interface's alternate setting,
 * so the task reads the state this often. */
#define POLL_TICKS pdMS_TO_TICKS(10)
/* A host that gets no frame for a few seconds reports a camera error. */
#define REPEAT_INTERVAL_US (1000 * 1000)
/* The largest frame takes 0.1 s at full speed. A transfer that is older was
 * lost with a stream that stopped and started between two polls. */
#define TRANSFER_TIMEOUT_US (2 * 1000 * 1000)
#define FRAMES_RETRY_US (1000 * 1000)

typedef struct {
    uint8_t *bytes;
    size_t size;
} frame_t;

static const struct {
    uint16_t width;
    uint16_t height;
} FRAMES[] = {{1280, 720}, {640, 480}, {640, 360}};

static SemaphoreHandle_t s_mutex;
static TaskHandle_t s_task;
/* The frames have memory only while the host reads the stream. TinyUSB reads
 * s_sending without the mutex, until the host ends the stream or the USB
 * stack is gone. The mutex protects the rest. */
static frame_t s_incoming, s_latest, s_sending;
static bool s_incoming_overflow, s_latest_fresh;
static bool s_usb_ready;
static atomic_bool s_source_open, s_source_ended;
static volatile bool s_busy;
/* What the host committed, and a count of its commits: a host commits before
 * each start of the stream. */
static jetkvm_camera_stream_t s_committed;
static uint32_t s_commits;
static jetkvm_camera_stream_t s_stream;
static jetkvm_camera_stats_t s_stats;
/* The transport sets the listener before or after USB prepares the camera,
 * so the listener has a lock that needs no allocation. */
static portMUX_TYPE s_listener_lock = portMUX_INITIALIZER_UNLOCKED;
static jetkvm_camera_stream_listener_t s_listener;
static void *s_listener_ctx;

static void lock(void) { xSemaphoreTake(s_mutex, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mutex); }

static void exchange(frame_t *left, frame_t *right)
{
    const frame_t held = *left;
    *left = *right;
    *right = held;
}

static void free_frames(void)
{
    frame_t *const frames[] = {&s_incoming, &s_latest, &s_sending};
    for (size_t i = 0; i < sizeof(frames) / sizeof(frames[0]); ++i) {
        heap_caps_free(frames[i]->bytes);
        *frames[i] = (frame_t) {0};
    }
}

static bool allocate_frames(void)
{
    if (s_latest.bytes) {
        return true;
    }
    jetkvm_memory_policy_reservation_t reservation = {0};
    const jetkvm_memory_policy_request_t request = {
        .psram_bytes = 3 * JETKVM_CAMERA_FRAME_MAX_BYTES,
        .psram_largest_block = JETKVM_CAMERA_FRAME_MAX_BYTES,
    };
    if (!jetkvm_memory_policy_reserve("USB camera frames", &request,
                                      &reservation)) {
        return false;
    }
    frame_t *const frames[] = {&s_incoming, &s_latest, &s_sending};
    bool allocated = true;
    for (size_t i = 0; i < sizeof(frames) / sizeof(frames[0]); ++i) {
        frames[i]->size = 0;
        frames[i]->bytes = heap_caps_malloc(JETKVM_CAMERA_FRAME_MAX_BYTES,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        allocated = allocated && frames[i]->bytes;
    }
    if (!allocated) {
        free_frames();
    }
    jetkvm_memory_policy_release(&reservation);
    return allocated;
}

int tud_video_commit_cb(uint_fast8_t ctl_idx, uint_fast8_t stm_idx,
                        video_probe_and_commit_control_t const *parameters)
{
    (void)ctl_idx;
    (void)stm_idx;
    if (parameters->bFrameIndex == 0 ||
        parameters->bFrameIndex > sizeof(FRAMES) / sizeof(FRAMES[0]) ||
        parameters->dwFrameInterval == 0 ||
        parameters->dwMaxPayloadTransferSize <= 2) {
        return VIDEO_ERROR_OUT_OF_RANGE;
    }
    jetkvm_camera_stream_t stream = {
        .width = FRAMES[parameters->bFrameIndex - 1].width,
        .height = FRAMES[parameters->bFrameIndex - 1].height,
        .fps = (uint8_t)(10000000U / parameters->dwFrameInterval),
    };
    stream.max_size = (uint32_t)stream.width * stream.height / 2U;
    if (stream.max_size > JETKVM_CAMERA_FRAME_MAX_BYTES) {
        stream.max_size = JETKVM_CAMERA_FRAME_MAX_BYTES;
    }
    /* Each payload has a 2-byte header, and the interval is in 100 ns. */
    const uint64_t payloads_per_second =
        tud_speed_get() == TUSB_SPEED_HIGH ? 8000U : 1000U;
    const uint64_t budget =
        (parameters->dwMaxPayloadTransferSize - 2U) * payloads_per_second *
        parameters->dwFrameInterval / 10000000U;
    stream.budget = budget < stream.max_size ? (uint32_t)budget :
                                               stream.max_size;
    lock();
    s_committed = stream;
    ++s_commits;
    unlock();
    return VIDEO_ERROR_NONE;
}

void tud_video_frame_xfer_complete_cb(uint_fast8_t ctl_idx,
                                      uint_fast8_t stm_idx)
{
    (void)ctl_idx;
    (void)stm_idx;
    s_busy = false;
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

static void camera_task(void *arg)
{
    (void)arg;
    uint32_t commits = 0;
    int64_t sent_at = 0;
    int64_t refused_at = -FRAMES_RETRY_US;
    bool usb_ready = false;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, usb_ready ? POLL_TICKS : portMAX_DELAY);
        const int64_t now = esp_timer_get_time();
        bool changed = false;
        lock();
        usb_ready = s_usb_ready;
        const bool host_reads = usb_ready && tud_video_n_streaming(0, 0);
        bool streaming = false;
        if (host_reads && now - refused_at >= FRAMES_RETRY_US) {
            streaming = allocate_frames();
            if (!streaming) {
                refused_at = now;
            }
        } else if (usb_ready && !host_reads) {
            free_frames();
        }
        const bool source_ended = atomic_exchange(&s_source_ended, false);
        if (streaming != s_stream.streaming ||
            (streaming && commits != s_commits)) {
            commits = s_commits;
            s_stream = streaming ? s_committed : (jetkvm_camera_stream_t) {0};
            s_stream.streaming = streaming;
            s_busy = false;
            s_sending.size = 0;
            s_latest_fresh = false;
            changed = true;
        }
        if (streaming && (changed || source_ended)) {
            /* The host gets a frame at once, also when no browser sends
             * one. */
            s_latest.size = jetkvm_camera_black_jpeg(
                s_latest.bytes, JETKVM_CAMERA_FRAME_MAX_BYTES,
                s_stream.width, s_stream.height);
            s_latest_fresh = true;
        }
        if (streaming && s_busy && now - sent_at > TRANSFER_TIMEOUT_US) {
            s_busy = false;
        }
        if (streaming && !s_busy) {
            const bool repeat = !s_latest_fresh && s_sending.size != 0 &&
                                now - sent_at >= REPEAT_INTERVAL_US;
            const frame_t *const next = s_latest_fresh ? &s_latest :
                                        repeat ? &s_sending : NULL;
            if (next) {
                s_busy = true;
                /* TinyUSB refuses a frame while it sends one, also one that
                 * s_busy no longer covers after the timeout. s_latest becomes
                 * s_sending only when TinyUSB has taken it. */
                if (tud_video_n_frame_xfer(0, 0, next->bytes, next->size)) {
                    if (!repeat) {
                        exchange(&s_latest, &s_sending);
                        s_latest_fresh = false;
                    }
                    sent_at = now;
                    ++s_stats.queued;
                    s_stats.repeated += repeat;
                } else {
                    s_busy = false;
                }
            }
        }
        unlock();
        portENTER_CRITICAL(&s_listener_lock);
        const jetkvm_camera_stream_listener_t listener = s_listener;
        void *const listener_ctx = s_listener_ctx;
        portEXIT_CRITICAL(&s_listener_lock);
        if (changed && listener) {
            listener(listener_ctx);
        }
    }
}

esp_err_t jetkvm_camera_prepare_usb(void)
{
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
        if (!s_mutex) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_task) {
        return ESP_OK;
    }
    jetkvm_memory_policy_reservation_t reservation = {0};
    const jetkvm_memory_policy_request_t request = {
        .internal_bytes = 4096,
        .psram_bytes = TASK_STACK_BYTES,
        .psram_largest_block = TASK_STACK_BYTES,
    };
    if (!jetkvm_memory_policy_reserve("USB camera", &request, &reservation)) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t error = ESP_OK;
    if (xTaskCreatePinnedToCoreWithCaps(
            camera_task, "usb_camera", TASK_STACK_BYTES, NULL, 5, &s_task, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_task = NULL;
        error = ESP_ERR_NO_MEM;
    }
    jetkvm_memory_policy_release(&reservation);
    return error;
}

void jetkvm_camera_usb_ready(bool ready)
{
    if (!s_mutex) {
        return;
    }
    lock();
    s_usb_ready = ready && s_task;
    unlock();
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

void jetkvm_camera_usb_stopped(void)
{
    if (!s_mutex) {
        return;
    }
    lock();
    free_frames();
    unlock();
}

void jetkvm_camera_set_stream_listener(
    jetkvm_camera_stream_listener_t listener, void *ctx)
{
    portENTER_CRITICAL(&s_listener_lock);
    s_listener = listener;
    s_listener_ctx = ctx;
    portEXIT_CRITICAL(&s_listener_lock);
}

void jetkvm_camera_get_stream(jetkvm_camera_stream_t *stream)
{
    memset(stream, 0, sizeof(*stream));
    if (!s_mutex) {
        return;
    }
    lock();
    *stream = s_stream;
    unlock();
}

void jetkvm_camera_get_stats(jetkvm_camera_stats_t *stats)
{
    memset(stats, 0, sizeof(*stats));
    if (!s_mutex) {
        return;
    }
    lock();
    *stats = s_stats;
    stats->usb_ready = s_usb_ready;
    stats->stream = s_stream;
    unlock();
}

void jetkvm_camera_reset_chunks(void)
{
    if (!s_mutex) {
        return;
    }
    lock();
    s_incoming.size = 0;
    s_incoming_overflow = false;
    unlock();
}

void jetkvm_camera_set_source(bool open)
{
    if (atomic_exchange(&s_source_open, open) && !open) {
        atomic_store(&s_source_ended, true);
    }
}

void jetkvm_camera_push_chunk(const uint8_t *data, size_t size, bool last)
{
    if (!s_task) {
        return;
    }
    lock();
    if (!s_incoming.bytes ||
        size > JETKVM_CAMERA_FRAME_MAX_BYTES - s_incoming.size) {
        s_incoming_overflow = true;
    } else {
        memcpy(s_incoming.bytes + s_incoming.size, data, size);
        s_incoming.size += size;
    }
    if (!last) {
        unlock();
        return;
    }
    const bool overflow = s_incoming_overflow;
    uint16_t width = 0;
    uint16_t height = 0;
    const bool jpeg = !overflow &&
                      jetkvm_camera_jpeg_size(s_incoming.bytes, s_incoming.size,
                                              &width, &height);
    bool accepted = false;
    ++s_stats.received;
    if (!s_stream.streaming || !atomic_load(&s_source_open)) {
        ++s_stats.dropped;
    } else if (!jpeg || width != s_stream.width || height != s_stream.height ||
               s_incoming.size > s_stream.max_size) {
        ++s_stats.rejected;
    } else {
        s_stats.dropped += s_latest_fresh;
        exchange(&s_incoming, &s_latest);
        s_latest_fresh = true;
        accepted = true;
    }
    s_incoming.size = 0;
    s_incoming_overflow = false;
    unlock();
    if (accepted) {
        xTaskNotifyGive(s_task);
    }
}
