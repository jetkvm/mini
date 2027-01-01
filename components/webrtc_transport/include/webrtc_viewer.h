/* A viewer outside WebRTC (the VNC server) as the one active session: it
 * takes over from a browser session, and a browser session takes over from
 * it. Input, video demand and the encoder's pacing work as for a browser. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WEBRTC_VIEWER_FORMAT_H264 = 0,
    /* One JPEG per frame. A frame that waits is replaced by a newer one. */
    WEBRTC_VIEWER_FORMAT_JPEG,
    /* The captured picture itself, through the pixels callback. */
    WEBRTC_VIEWER_FORMAT_PIXELS,
} webrtc_viewer_format_t;

typedef struct {
    const uint8_t *data;
    size_t size;
    uint16_t width;
    uint16_t height;
    bool jpeg;
    /* H.264: starts with SPS, PPS and an IDR picture. */
    bool keyframe;
    /* H.264: the first picture of a new stream. */
    bool stream_start;
} webrtc_viewer_frame_t;

/* O_UYY_E_VYY: a line has 3 bytes per pixel pair, one chroma byte (U on even
 * lines, V on odd lines) and two luma bytes; limited-range BT.601. */
typedef struct {
    const uint8_t *data;
    size_t stride;
    uint16_t width;
    uint16_t height;
} webrtc_viewer_pixels_t;

typedef struct {
    /* Peer task: frame() may be called now. */
    bool (*ready)(void *ctx);
    /* Peer task: copies the frame and returns. False when it has no room;
     * the stream then restarts with a keyframe. */
    bool (*frame)(const webrtc_viewer_frame_t *frame, void *ctx);
    /* Encode task, which holds the capture buffer meanwhile. */
    void (*pixels)(const webrtc_viewer_pixels_t *pixels, void *ctx);
    void *ctx;
} webrtc_viewer_callbacks_t;

typedef struct {
    /* Generation for jetkvm_hid_input_submit_event(); 0 until input is
     * accepted. It changes while the session lives. */
    uint32_t hid_generation;
    bool mode_valid;
    uint16_t width;
    uint16_t height;
} webrtc_viewer_state_t;

/* Once, before the first session. The callbacks and ctx stay valid for the
 * device's lifetime: one can still run after webrtc_viewer_close(). */
void webrtc_viewer_set_callbacks(const webrtc_viewer_callbacks_t *callbacks);

esp_err_t webrtc_viewer_open(uint32_t *session_id);
void webrtc_viewer_close(uint32_t session_id);
/* False once another session took over or the session was closed. */
bool webrtc_viewer_get_state(uint32_t session_id, webrtc_viewer_state_t *state);
/* A change starts a new stream. quality is the JPEG quality, 1 to 100. */
void webrtc_viewer_set_format(uint32_t session_id, webrtc_viewer_format_t format,
                              uint8_t quality);
/* ready() may return true now. */
void webrtc_viewer_wake(void);

/* For the video pipeline: H264 while no viewer is open. */
webrtc_viewer_format_t webrtc_viewer_format(uint8_t *quality);
void webrtc_viewer_offer_pixels(const webrtc_viewer_pixels_t *pixels);

#ifdef __cplusplus
}
#endif
