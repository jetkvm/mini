/* The capture side of jetkvm_video_screenshot(). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "dma_cache_fastpath.h"
#include "esp_err.h"

/* A completed capture buffer whose LOCKED bit the screenshot owns. It holds
 * the buffer for one PPA pass, and for the JPEG encode when the picture is
 * in the buffer, rearms the buffer's cache fast path and gives it back
 * through release. */
typedef struct {
    const uint8_t *pixels;
    uint16_t width;
    uint16_t height;
    /* The bridge sends full-range colour (a JPEG viewer is connected). */
    bool full_range;
    int8_t buffer_index;
    dma_cache_fastpath_handle_t fastpath;
    /* DMA memory of the capture pool that no frame uses until
     * video_screenshot_drain() returns, of any alignment. The scaled picture
     * goes there: beside a browser session the PSRAM heap has no room for
     * it. scratch_in_buffer: the memory is the rest of this buffer after
     * its frame, and capture writes there again after release. */
    uint8_t *scratch;
    size_t scratch_bytes;
    bool scratch_in_buffer;
    void (*release)(void *arg, int8_t buffer_index);
    void *release_arg;
} video_screenshot_frame_t;

/* Per-frame path of the encode task. True when a waiting screenshot took
 * the frame; the caller then must not release it. */
bool video_screenshot_offer(const video_screenshot_frame_t *frame);

/* Gives back a frame that no screenshot has taken yet and waits until the
 * screenshot has released the frame it took and is done with the scratch
 * memory. Call with the producer stopped
 * and the encode task drained, before the capture buffers change state. */
esp_err_t video_screenshot_drain(uint32_t timeout_ms);

/* True for 30 s after a screenshot call: capture keeps running without a
 * browser session, and video sleep and the idle host display wait. */
bool video_screenshot_demand_active(void);
