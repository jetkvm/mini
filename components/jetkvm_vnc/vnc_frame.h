/* The one picture that waits for the viewer or is on its way to it. The
 * video tasks fill it, the server's task sends it. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "rfb_codec.h"

typedef enum {
    VNC_PLACEHOLDER_NONE = 0,
    VNC_PLACEHOLDER_NO_SIGNAL,
    /* OS Services sends H.264, which the viewer does not take. */
    VNC_PLACEHOLDER_NEEDS_H264,
} vnc_placeholder_t;

typedef struct {
    const uint8_t *data;
    size_t size;
    uint16_t width;
    uint16_t height;
} vnc_update_t;

/* Once, before the first viewer. wake() tells the server's task to look at
 * vnc_frame_take() and vnc_frame_unsupported() again. */
esp_err_t vnc_frame_init(void (*wake)(void));
esp_err_t vnc_frame_open(void);
/* Waits for a video task that still fills the picture. */
void vnc_frame_close(void);
/* Drops a waiting picture; the next ones have this form. */
void vnc_frame_configure(rfb_mode_t mode, const rfb_pixel_format_t *format, bool zrle);
/* The viewer waits for an update. */
void vnc_frame_request(bool requested);
/* The next picture is a whole one. */
void vnc_frame_refresh(void);
/* True once a picture waits. It stays until vnc_frame_done(), or until
 * vnc_frame_configure() if it is not being sent. */
bool vnc_frame_take(vnc_update_t *update);
void vnc_frame_sending(void);
void vnc_frame_done(void);
/* The video is H.264 only, and the viewer does not take it. */
bool vnc_frame_unsupported(void);
/* Draws tiles of the placeholder from *tile on and moves it past them.
 * Returns false while the picture is in use. */
bool vnc_frame_placeholder(vnc_placeholder_t kind, uint16_t width, uint16_t height,
                           unsigned *tile);
unsigned vnc_frame_tiles(uint16_t width, uint16_t height);
