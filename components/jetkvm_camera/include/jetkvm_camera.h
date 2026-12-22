#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The USB camera: JPEG frames from the browser go to the host as the frames
 * of a UVC Motion-JPEG stream. The host chooses the frame size and rate, and
 * the browser must send frames of that size. */

/* The largest frame the device takes, whatever the stream. The camera
 * allocates three buffers of this size in PSRAM when the host starts the
 * stream, and frees them when the stream ends. When the memory policy refuses
 * them, the camera sends nothing and asks again each second. The browser aims
 * for 28 kB at 1280x720 and sends no frame of more than two times its aim
 * above its lowest quality. */
#define JETKVM_CAMERA_FRAME_MAX_BYTES (96U * 1024U)

typedef struct {
    /* The host reads the stream. The other fields have a meaning only then. */
    bool streaming;
    uint16_t width;
    uint16_t height;
    uint8_t fps;
    /* The largest frame the device takes for this stream. */
    uint32_t max_size;
    /* The largest frame that USB carries in one frame interval. */
    uint32_t budget;
} jetkvm_camera_stream_t;

typedef struct {
    bool usb_ready;
    jetkvm_camera_stream_t stream;
    /* Frames from the browser. */
    uint32_t received;
    /* Frames given to USB, placeholder and repeated frames included. */
    uint32_t queued;
    /* Times a frame went to USB again because no newer one came for a second. */
    uint32_t repeated;
    /* Frames that came while the host did not read the stream, or that a
     * newer frame replaced before USB took them. */
    uint32_t dropped;
    /* Frames that are not a JPEG of the stream's size, or are too large. */
    uint32_t rejected;
} jetkvm_camera_stats_t;

/* Called when the stream starts, stops or changes, from the camera's task. */
typedef void (*jetkvm_camera_stream_listener_t)(void *ctx);

/* Start the task. USB ownership serializes prepare, ready and stopped. */
esp_err_t jetkvm_camera_prepare_usb(void);
void jetkvm_camera_usb_ready(bool ready);
/* Free the frame buffers. Only after the USB stack is uninstalled: until then
 * it can still read the frame that it sends. */
void jetkvm_camera_usb_stopped(void);

void jetkvm_camera_set_stream_listener(
    jetkvm_camera_stream_listener_t listener, void *ctx);
void jetkvm_camera_get_stream(jetkvm_camera_stream_t *stream);
void jetkvm_camera_get_stats(jetkvm_camera_stats_t *stats);

/* One piece of a frame from the browser, in order. `last` ends the frame.
 * One caller at a time. */
void jetkvm_camera_push_chunk(const uint8_t *data, size_t size, bool last);
/* Forget the pieces of a frame that did not end. */
void jetkvm_camera_reset_chunks(void);
/* If a browser sends a picture. Without one, each frame is refused, and a
 * host with an open stream gets a black frame in place of the last picture.
 * Safe in a critical section. */
void jetkvm_camera_set_source(bool open);

/* Width and height from the frame header of a JPEG. */
bool jetkvm_camera_jpeg_size(const uint8_t *jpeg, size_t size,
                             uint16_t *width, uint16_t *height);
/* A black baseline JPEG of the given size in `destination`. Returns its
 * length, or 0 when `capacity` is too small. */
size_t jetkvm_camera_black_jpeg(uint8_t *destination, size_t capacity,
                                uint16_t width, uint16_t height);

#ifdef __cplusplus
}
#endif
