/* Sizes and pixel work of jetkvm_video_screenshot() that need no hardware:
 * the PPA scale of a region, the JPEG encode size, the edge padding, the
 * fingerprint and the JPEG size fields. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VIDEO_SCREENSHOT_MAX_WIDTH 1280U
#define VIDEO_SCREENSHOT_MAX_HEIGHT 720U
#define VIDEO_SCREENSHOT_FULL_MAX_WIDTH 1920U
#define VIDEO_SCREENSHOT_FULL_MAX_HEIGHT 1920U
/* PPA SRM scales in 1/16 steps, and for YUV420 output the driver clears the
 * odd 1/16 bit: a usable scale is a whole number of eighths. */
#define VIDEO_SCREENSHOT_SCALE_STEPS 8U
/* The YUV420 JPEG MCU. The encoder reads whole MCUs with a row stride equal
 * to the encode width. */
#define VIDEO_SCREENSHOT_MCU 16U
#define VIDEO_SCREENSHOT_PICTURE_MAX_BYTES \
    ((size_t)VIDEO_SCREENSHOT_MAX_WIDTH * VIDEO_SCREENSHOT_MAX_HEIGHT * 3U / 2U)
#define VIDEO_SCREENSHOT_SIG_COLS 32U
#define VIDEO_SCREENSHOT_SIG_ROWS 18U
#define VIDEO_SCREENSHOT_SIG_CELLS \
    (VIDEO_SCREENSHOT_SIG_COLS * VIDEO_SCREENSHOT_SIG_ROWS)
/* Per-cell mean luma delta that ignores 1-2 LSB HDMI/YUV jitter while
 * detecting real UI changes. */
#define VIDEO_SCREENSHOT_SIG_CELL_DELTA 6U

_Static_assert(VIDEO_SCREENSHOT_MAX_WIDTH % VIDEO_SCREENSHOT_MCU == 0 &&
               VIDEO_SCREENSHOT_MAX_HEIGHT % VIDEO_SCREENSHOT_MCU == 0,
               "the largest encode size is the largest picture");
_Static_assert(VIDEO_SCREENSHOT_FULL_MAX_WIDTH % VIDEO_SCREENSHOT_MCU == 0 &&
               VIDEO_SCREENSHOT_FULL_MAX_HEIGHT % VIDEO_SCREENSHOT_MCU == 0,
               "the largest full encode size is whole MCUs");

typedef struct {
    /* The source block of the PPA pass: even offsets and sizes. */
    uint16_t source_x;
    uint16_t source_y;
    uint16_t source_width;
    uint16_t source_height;
    uint8_t scale_eighths;
    /* The picture, also the size in the JPEG header: even. */
    uint16_t width;
    uint16_t height;
    /* The PPA output picture and the JPEG encode size: whole MCUs. */
    uint16_t encode_width;
    uint16_t encode_height;
} video_screenshot_plan_t;

static inline uint32_t video_screenshot_align_mcu(uint32_t value)
{
    return (value + VIDEO_SCREENSHOT_MCU - 1U) & ~(VIDEO_SCREENSHOT_MCU - 1U);
}

/* The largest scale that fits the source in max_width x max_height without
 * upscaling; 0 when none does. */
static inline uint32_t video_screenshot_scale_for(uint32_t width,
                                                  uint32_t height,
                                                  uint32_t max_width,
                                                  uint32_t max_height)
{
    const uint32_t limit_w =
        max_width != 0U ? max_width : VIDEO_SCREENSHOT_MAX_WIDTH;
    const uint32_t limit_h =
        max_height != 0U ? max_height : VIDEO_SCREENSHOT_MAX_HEIGHT;
    for (uint32_t eighths = VIDEO_SCREENSHOT_SCALE_STEPS; eighths > 0U;
         eighths--) {
        if (width * eighths / VIDEO_SCREENSHOT_SCALE_STEPS <= limit_w &&
            height * eighths / VIDEO_SCREENSHOT_SCALE_STEPS <= limit_h) {
            return eighths;
        }
    }
    return 0U;
}

/* The largest scale that fits the source in 1280x720 without upscaling; 0
 * when none does. */
static inline uint32_t video_screenshot_scale(uint32_t width, uint32_t height)
{
    return video_screenshot_scale_for(width, height, VIDEO_SCREENSHOT_MAX_WIDTH,
                                      VIDEO_SCREENSHOT_MAX_HEIGHT);
}

/* The PPA scales in blocks of 16 input pixels. With YUV420 output it never
 * completes an operation whose last, partial block scales to an odd or
 * fractional size, and a blocking call then waits forever. The source span
 * loses two pixels at its end until that block scales to a whole even size;
 * the scaled span is then even and fits the encode stride. */
static inline bool video_screenshot_fit(uint32_t *source, uint32_t eighths,
                                        uint32_t *picture, uint32_t *encode)
{
    while (*source >= 2U) {
        const uint32_t scaled = *source * eighths /
                                VIDEO_SCREENSHOT_SCALE_STEPS;
        *picture = scaled & ~1U;
        *encode = video_screenshot_align_mcu(*picture);
        if (*picture < 2U) {
            return false;
        }
        if (scaled <= *encode &&
            (*source % 16U) * eighths % 16U == 0U) {
            return true;
        }
        *source -= 2U;
    }
    return false;
}

/* A region of width 0 is the whole frame. False for a region outside the
 * frame or a frame that no scale fits. */
static inline bool video_screenshot_plan_for(uint16_t frame_width,
                                             uint16_t frame_height,
                                             uint16_t x, uint16_t y,
                                             uint16_t width, uint16_t height,
                                             uint16_t max_width,
                                             uint16_t max_height,
                                             video_screenshot_plan_t *plan)
{
    const uint32_t frame_right = frame_width & ~1U;
    const uint32_t frame_bottom = frame_height & ~1U;
    uint32_t left = 0U;
    uint32_t top = 0U;
    uint32_t right = frame_right;
    uint32_t bottom = frame_bottom;
    if (width != 0U) {
        if (height == 0U || (uint32_t)x + width > frame_width ||
            (uint32_t)y + height > frame_height) {
            return false;
        }
        left = x & ~1U;
        top = y & ~1U;
        right = ((uint32_t)x + width + 1U) & ~1U;
        bottom = ((uint32_t)y + height + 1U) & ~1U;
        right = right < frame_right ? right : frame_right;
        bottom = bottom < frame_bottom ? bottom : frame_bottom;
    }
    if (right < left + 2U || bottom < top + 2U) {
        return false;
    }
    uint32_t source_width = right - left;
    uint32_t source_height = bottom - top;
    const uint32_t eighths = video_screenshot_scale_for(
        source_width, source_height, max_width, max_height);
    uint32_t picture_width = 0U;
    uint32_t picture_height = 0U;
    uint32_t encode_width = 0U;
    uint32_t encode_height = 0U;
    if (eighths == 0U ||
        !video_screenshot_fit(&source_width, eighths, &picture_width,
                              &encode_width) ||
        !video_screenshot_fit(&source_height, eighths, &picture_height,
                              &encode_height)) {
        return false;
    }
    *plan = (video_screenshot_plan_t) {
        .source_x = (uint16_t)left,
        .source_y = (uint16_t)top,
        .source_width = (uint16_t)source_width,
        .source_height = (uint16_t)source_height,
        .scale_eighths = (uint8_t)eighths,
        .width = (uint16_t)picture_width,
        .height = (uint16_t)picture_height,
        .encode_width = (uint16_t)encode_width,
        .encode_height = (uint16_t)encode_height,
    };
    return true;
}

static inline bool video_screenshot_plan(uint16_t frame_width,
                                         uint16_t frame_height,
                                         uint16_t x, uint16_t y,
                                         uint16_t width, uint16_t height,
                                         video_screenshot_plan_t *plan)
{
    return video_screenshot_plan_for(frame_width, frame_height, x, y, width,
                                     height, VIDEO_SCREENSHOT_MAX_WIDTH,
                                     VIDEO_SCREENSHOT_MAX_HEIGHT, plan);
}

/* O_UYY_E_VYY: a line has 3 bytes per pixel pair, one chroma byte (U and V
 * lines alternate) and two luma bytes. The encoder reads the encode size, so
 * the columns and lines past the picture repeat its edge; stale memory there
 * would bleed into the edge blocks. */
static inline void video_screenshot_pad(uint8_t *pixels, uint32_t width,
                                        uint32_t height,
                                        uint32_t encode_width,
                                        uint32_t encode_height)
{
    const size_t line = (size_t)encode_width * 3U / 2U;
    const size_t edge = ((size_t)width / 2U - 1U) * 3U;
    for (uint32_t row = 0U; row < height; row++) {
        uint8_t *bytes = pixels + (size_t)row * line;
        for (size_t at = edge + 3U; at < line; at += 3U) {
            bytes[at] = bytes[edge];
            bytes[at + 1U] = bytes[edge + 2U];
            bytes[at + 2U] = bytes[edge + 2U];
        }
    }
    for (uint32_t row = height; row < encode_height; row++) {
        memcpy(pixels + (size_t)row * line,
               pixels + (size_t)(height - 2U + (row & 1U)) * line, line);
    }
}

/* Every step is a bijection of the state, so two pictures that differ in
 * one word always differ in the result. Padding is not hashed. */
static inline uint32_t video_screenshot_fingerprint(const uint8_t *pixels,
                                                    uint32_t width,
                                                    uint32_t height,
                                                    uint32_t encode_width)
{
    const size_t line = (size_t)encode_width * 3U / 2U;
    const size_t used = (size_t)width * 3U / 2U;
    uint32_t hash = 2166136261U;
    for (uint32_t row = 0U; row < height; row++) {
        const uint8_t *bytes = (const uint8_t *)__builtin_assume_aligned(
            pixels + (size_t)row * line, 4);
        size_t at = 0U;
        for (; at + 4U <= used; at += 4U) {
            uint32_t word;
            memcpy(&word, bytes + at, sizeof(word));
            hash = (hash ^ word) * 16777619U;
        }
        for (; at < used; at++) {
            hash = (hash ^ bytes[at]) * 16777619U;
        }
    }
    hash ^= hash >> 16;
    hash *= 0x85ebca6bU;
    hash ^= hash >> 13;
    hash *= 0xc2b2ae35U;
    hash ^= hash >> 16;
    return hash;
}

static inline void video_screenshot_luma_signature(
    const uint8_t *pixels, uint32_t width, uint32_t height,
    uint32_t encode_width, uint8_t out[VIDEO_SCREENSHOT_SIG_CELLS])
{
    if (width == 0U || height == 0U) {
        memset(out, 0, VIDEO_SCREENSHOT_SIG_CELLS);
        return;
    }
    const size_t line = (size_t)encode_width * 3U / 2U;
    uint32_t col_start[VIDEO_SCREENSHOT_SIG_COLS];
    uint32_t col_end[VIDEO_SCREENSHOT_SIG_COLS];
    for (uint32_t c = 0U; c < VIDEO_SCREENSHOT_SIG_COLS; c++) {
        uint32_t x0 = (c * width) / VIDEO_SCREENSHOT_SIG_COLS;
        uint32_t x1 = ((c + 1U) * width) / VIDEO_SCREENSHOT_SIG_COLS;
        if (x1 <= x0) {
            x1 = x0 + 1U;
        }
        col_start[c] = x0;
        col_end[c] = x1;
    }
    for (uint32_t r = 0U; r < VIDEO_SCREENSHOT_SIG_ROWS; r++) {
        uint32_t y0 = (r * height) / VIDEO_SCREENSHOT_SIG_ROWS;
        uint32_t y1 = ((r + 1U) * height) / VIDEO_SCREENSHOT_SIG_ROWS;
        if (y1 <= y0) {
            y1 = y0 + 1U;
        }
        uint32_t sums[VIDEO_SCREENSHOT_SIG_COLS] = { 0 };
        for (uint32_t y = y0; y < y1; y++) {
            const uint8_t *bytes = pixels + (size_t)y * line;
            for (uint32_t c = 0U; c < VIDEO_SCREENSHOT_SIG_COLS; c++) {
                uint32_t sum = sums[c];
                uint32_t x = col_start[c];
                const uint32_t end = col_end[c];
                if ((x & 1U) != 0U && x < end) {
                    sum += bytes[(size_t)(x >> 1) * 3U + 2U];
                    x++;
                }
                while (x + 2U <= end) {
                    const size_t at = (size_t)(x >> 1) * 3U;
                    sum += (uint32_t)bytes[at + 1U] + bytes[at + 2U];
                    x += 2U;
                }
                if (x < end) {
                    sum += bytes[(size_t)(x >> 1) * 3U + 1U];
                }
                sums[c] = sum;
            }
        }
        const uint32_t rows = y1 - y0;
        uint8_t *row_out = out + (size_t)r * VIDEO_SCREENSHOT_SIG_COLS;
        for (uint32_t c = 0U; c < VIDEO_SCREENSHOT_SIG_COLS; c++) {
            const uint32_t count = rows * (col_end[c] - col_start[c]);
            row_out[c] = (uint8_t)((sums[c] + count / 2U) / count);
        }
    }
}

static inline uint32_t video_screenshot_luma_diff_permille(
    const uint8_t a[VIDEO_SCREENSHOT_SIG_CELLS],
    const uint8_t b[VIDEO_SCREENSHOT_SIG_CELLS])
{
    uint32_t changed = 0U;
    for (size_t i = 0U; i < VIDEO_SCREENSHOT_SIG_CELLS; i++) {
        const uint32_t diff = a[i] >= b[i] ?
            (uint32_t)(a[i] - b[i]) : (uint32_t)(b[i] - a[i]);
        if (diff >= VIDEO_SCREENSHOT_SIG_CELL_DELTA) {
            changed++;
        }
    }
    if (changed == 0U) {
        return 0U;
    }
    const uint32_t permille =
        (changed * 1000U + VIDEO_SCREENSHOT_SIG_CELLS / 2U) /
        VIDEO_SCREENSHOT_SIG_CELLS;
    return permille > 0U ? permille : 1U;
}

/* The encoder writes the encode size into SOF0. With the picture size there,
 * decoders drop the padding of the edge MCUs. Returns the header length (the
 * end of the SOS segment), 0 when the header has no SOF0 before SOS. */
static inline size_t video_screenshot_jpeg_set_size(uint8_t *jpeg,
                                                    size_t size,
                                                    uint16_t width,
                                                    uint16_t height)
{
    if (size < 4U || jpeg[0] != 0xffU || jpeg[1] != 0xd8U) {
        return 0U;
    }
    bool sized = false;
    size_t at = 2U;
    while (at + 4U <= size && jpeg[at] == 0xffU) {
        const uint8_t marker = jpeg[at + 1U];
        const size_t length = ((size_t)jpeg[at + 2U] << 8) | jpeg[at + 3U];
        if (length < 2U || at + 2U + length > size) {
            return 0U;
        }
        if (marker == 0xc0U) {
            if (length < 8U) {
                return 0U;
            }
            jpeg[at + 5U] = (uint8_t)(height >> 8);
            jpeg[at + 6U] = (uint8_t)height;
            jpeg[at + 7U] = (uint8_t)(width >> 8);
            jpeg[at + 8U] = (uint8_t)width;
            sized = true;
        }
        at += 2U + length;
        if (marker == 0xdaU) {
            return sized ? at : 0U;
        }
    }
    return 0U;
}
