/* VNC (RFB 3.8) server on port 5900. A viewer is the device's one remote
 * user: it takes over from a browser session, and the reverse. */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Loads the settings, registers getVNCState, setVNCEnabled and
 * setVNCPassword, and starts the server if it is enabled. Call once, before
 * webrtc_transport_start(), which accepts the first RPCs. name is the desktop name that viewers show. */
esp_err_t jetkvm_vnc_start(const char *name);

#ifdef __cplusplus
}
#endif
