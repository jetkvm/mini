/* JetKVM P4 HDMI capture and H.264 pipeline lifecycle. */
#ifndef JETKVM_VIDEO_H
#define JETKVM_VIDEO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "webrtc_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The source of "videoEncode" in /webrtc/stats: the encoder's times since
 * boot, all zero before the first frame. Callable from any task, also before
 * jetkvm_video_start(); main registers it with
 * webrtc_transport_set_video_encode_source(). */
void jetkvm_video_get_encode_stats(webrtc_transport_video_encode_t *encode);

/* The source of "hdmiReceiver" in /webrtc/stats: copies of what the capture
 * task read from the receiver chip last. It reads no register. Callable from
 * any task, also before jetkvm_video_start(); main registers it with
 * webrtc_transport_set_hdmi_receiver_source(). */
void jetkvm_video_get_hdmi_receiver_stats(
    webrtc_transport_hdmi_receiver_t *receiver);

/* Allocates the video buffers for the device's lifetime: six capture slots
 * and the H.264 DB buffer of the largest mode (about 21.8 MB of PSRAM). Call
 * once at boot, before other long-lived PSRAM owners and before
 * jetkvm_video_start(); mode changes never free or request them again. */
esp_err_t jetkvm_video_reserve_buffers(void);

/* Starts the persistent capture-owner task. The current firmware has no
 * runtime shutdown path; reset/OTA remains the lifecycle boundary. */
esp_err_t jetkvm_video_start(void);

/* Runtime state consumed by the screen and settings RPC adapters. */
/* Cached source +5 V presence, also updated while the host display is hidden
 * or capture is asleep. Does not require a supported video mode or a viewer. */
bool jetkvm_video_is_hdmi_connected(void);
bool jetkvm_video_is_sleep_active(void);

/* Ethernet boards use the physical link state to select the local LCD mode:
 * link down falls back to HDMI preview, while link up restores H.264/WebRTC.
 * The capture-owner task performs the actual pipeline rebuild. */
void jetkvm_video_set_network_available(bool available);

/* Policy values are persisted by the caller before being published here. */
void jetkvm_video_set_host_display_idle_enabled(bool enabled);
void jetkvm_video_set_sleep_after_seconds(int32_t duration_seconds);
/* Off: a mode above the pixel rate of 1080p30 is refused. On: it is captured
 * with the bridge's CSI lanes above their specified rate, and every second
 * frame is encoded. The capture task rebuilds the pipeline on a change. */
void jetkvm_video_set_force_1080p60(bool enabled);

/* Suspend/resume the capture pipeline while an OTA install runs; see the gate
 * in jetkvm_video.c for why a running capture would tear the session down. */
void jetkvm_video_set_capture_suspended(bool suspended);
/* True while capture is suspended; present_guest and restore_physical
 * requests wait until it resumes. */
bool jetkvm_video_capture_suspended(void);

/* OS Services guest video owns the HDMI receiver while the computer's own
 * display output is replaced by the sender's stream. Both calls queue a
 * request to the capture task and return at once: present_guest stops the
 * physical capture and programs the given 256-byte EDID (HPD low ~2 s);
 * restore_physical reprograms the stored EDID preset and resumes capture. */
esp_err_t jetkvm_video_present_guest(const uint8_t edid[256]);
esp_err_t jetkvm_video_restore_physical(void);
/* True from the moment present_guest is accepted until restore completes. */
bool jetkvm_video_guest_owns_display(void);
/* True once the EDID of the latest accepted present_guest is on the bridge
 * and HPD is high again; false again at each present_guest/restore_physical. */
bool jetkvm_video_guest_display_presented(void);
/* While the guest display is presented, physical capture is down and its
 * frame buffers are idle. Lends the first count of them (DMA-capable PSRAM,
 * *bytes each) to service video until jetkvm_video_return_guest_buffers();
 * hardware capture stays down until then, also after a restore. The caller
 * writes back its cache lines before the return. ESP_ERR_INVALID_STATE
 * unless presented and nothing is lent. */
esp_err_t jetkvm_video_lend_guest_buffers(uint8_t *buffers[], size_t count,
                                          size_t *bytes);
void jetkvm_video_return_guest_buffers(void);

typedef enum {
    JETKVM_VIDEO_SCREENSHOT_OK = 0,
    /* No picture from the connected computer within the wait. */
    JETKVM_VIDEO_SCREENSHOT_NO_SIGNAL,
    /* OS Services sends the video (jetkvm_video_guest_owns_display()), and
     * its sender makes no screenshots. */
    JETKVM_VIDEO_SCREENSHOT_GUEST_VIDEO,
    /* The video switches between OS Services and the HDMI capture. */
    JETKVM_VIDEO_SCREENSHOT_GUEST_SWITCHING,
    /* The request did not reach OS Services. */
    JETKVM_VIDEO_SCREENSHOT_GUEST_NOT_SENT,
    JETKVM_VIDEO_SCREENSHOT_GUEST_NO_ANSWER,
    /* OS Services answered that it could not make the screenshot. */
    JETKVM_VIDEO_SCREENSHOT_GUEST_FAILED,
    /* The JPEG of OS Services is larger than
     * JETKVM_VIDEO_GUEST_SCREENSHOT_MAX_BYTES. */
    JETKVM_VIDEO_SCREENSHOT_GUEST_TOO_LARGE,
    /* The JPEG of OS Services does not have the size of its answer. */
    JETKVM_VIDEO_SCREENSHOT_GUEST_WRONG_IMAGE,
    /* Capture is suspended (jetkvm_video_capture_suspended()). */
    JETKVM_VIDEO_SCREENSHOT_SUSPENDED,
    JETKVM_VIDEO_SCREENSHOT_INVALID_REGION,
    JETKVM_VIDEO_SCREENSHOT_NO_MEMORY,
    /* A browser session starts and needs the memory of a screenshot. */
    JETKVM_VIDEO_SCREENSHOT_SESSION_START,
    JETKVM_VIDEO_SCREENSHOT_FAILED,
} jetkvm_video_screenshot_result_t;

typedef struct {
    /* Source pixels. crop_width 0 is the whole frame. The region grows to
     * even edges. */
    uint16_t crop_x;
    uint16_t crop_y;
    uint16_t crop_width;
    uint16_t crop_height;
    /* The sizes only. The call scales nothing, so it costs the video
     * stream no frame. */
    bool sizes_only;
    /* No JPEG: the sizes and the fingerprint only. */
    bool fingerprint_only;
    /* With fingerprint_only: the JPEG also, when the fingerprint is
     * unchanged_fingerprint. */
    bool jpeg_if_unchanged;
    uint32_t unchanged_fingerprint;
    /* The wait for a frame while frames come. When no frame came in the
     * last second (video sleep, hidden host display, a new mode), the wait
     * is at least JETKVM_VIDEO_SCREENSHOT_COLD_START_MS. */
    uint32_t timeout_ms;
    /* While OS Services sends the video: how long OS Services may wait for
     * a still picture. */
    uint16_t settle_ms;
    /* Maximum output image size in pixels; 0 uses the default 1280x720. */
    uint16_t max_width;
    uint16_t max_height;
    /* 0 uses default quality 80 with retry 50; 1..100 uses that quality only. */
    uint8_t jpeg_quality;
} jetkvm_video_screenshot_request_t;

#define JETKVM_VIDEO_SCREENSHOT_COLD_START_MS 8000U
/* The largest screenshot. */
#define JETKVM_VIDEO_SCREENSHOT_MAX_WIDTH 1280U
#define JETKVM_VIDEO_SCREENSHOT_MAX_HEIGHT 720U
#define JETKVM_VIDEO_SCREENSHOT_FULL_MAX_WIDTH 1920U
#define JETKVM_VIDEO_SCREENSHOT_FULL_MAX_HEIGHT 1920U
#define JETKVM_VIDEO_SCREENSHOT_SIG_BYTES 576U
/* The largest JPEG that a screenshot of OS Services can have. */
#define JETKVM_VIDEO_GUEST_SCREENSHOT_MAX_BYTES (1024U * 1024U)

typedef struct {
    /* The HDMI frame. */
    uint16_t source_width;
    uint16_t source_height;
    /* The whole frame as a screenshot shows it: the source scaled by a whole
     * number of eighths to fit 1280x720, never up, rounded down to even. */
    uint16_t width;
    uint16_t height;
    /* The part of the HDMI frame, from its top left corner, that the whole
     * frame screenshot shows: up to 14 pixels less than the frame at the
     * right and at the bottom. */
    uint16_t shown_width;
    uint16_t shown_height;
    /* This JPEG: width x height for the whole frame, the region at the
     * largest such scale that fits 1280x720 for a crop. */
    uint16_t jpeg_width;
    uint16_t jpeg_height;
    /* With fingerprint_only, a hash of the scaled picture of this request:
     * equal for equal pictures, so it changes when the screen changes. */
    uint32_t fingerprint;
    bool has_signature;
    uint8_t signature[JETKVM_VIDEO_SCREENSHOT_SIG_BYTES];
    /* NULL when the request asked for no JPEG. Free with
     * jetkvm_video_screenshot_free(). */
    uint8_t *jpeg;
    size_t jpeg_size;
    /* OS Services made the screenshot from its video. */
    bool guest;
} jetkvm_video_screenshot_t;

uint32_t jetkvm_video_screenshot_signature_diff_permille(
    const uint8_t a[JETKVM_VIDEO_SCREENSHOT_SIG_BYTES],
    const uint8_t b[JETKVM_VIDEO_SCREENSHOT_SIG_BYTES]);

/* Scales the next captured frame with the PPA and encodes it with the
 * hardware JPEG encoder. Blocks; callable from any task, one call at a time.
 * The scale of a whole 1080p frame takes PSRAM bus time from the H.264
 * encoder, which has none to spare at 1080p30: the stream of a browser
 * session loses about one frame for each such call.
 * Each call keeps capture running for 30 s after it, also without a browser
 * session and against video sleep and the idle host display setting. The
 * sizes are filled as far as known, also on failure. */
jetkvm_video_screenshot_result_t jetkvm_video_screenshot(
    const jetkvm_video_screenshot_request_t *request,
    jetkvm_video_screenshot_t *screenshot);
void jetkvm_video_screenshot_free(jetkvm_video_screenshot_t *screenshot);

/* A browser session that starts needs the PSRAM that a screenshot holds for
 * its picture. pause() refuses new screenshots, ends the wait of the one that
 * runs and waits until it has freed its memory; false when it still runs
 * after timeout_ms. Call resume() once after each pause(), when the session
 * has reserved its memory. */
bool jetkvm_video_screenshot_pause(uint32_t timeout_ms);
void jetkvm_video_screenshot_resume(void);
/* A pause() is in effect. */
bool jetkvm_video_screenshot_paused(void);

/*
 * While OS Services sends the video, jetkvm_video_screenshot() asks this
 * provider, with the call's lock held. The provider fills the sizes in
 * pixels of the stream (shown is the whole stream), sets guest and returns
 * the JPEG in PSRAM. With sizes_only it asks OS Services nothing. With
 * fingerprint_only it returns no fingerprint, and the JPEG that OS Services
 * takes when the picture is still or when settle_ms has passed. It returns
 * JETKVM_VIDEO_SCREENSHOT_SESSION_START soon after
 * jetkvm_video_screenshot_paused() turns true.
 */
typedef jetkvm_video_screenshot_result_t (*jetkvm_video_guest_screenshot_t)(
    const jetkvm_video_screenshot_request_t *request,
    jetkvm_video_screenshot_t *screenshot);
void jetkvm_video_set_guest_screenshot(jetkvm_video_guest_screenshot_t provider);

#ifdef __cplusplus
}
#endif

#endif /* JETKVM_VIDEO_H */
