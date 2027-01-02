#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifndef VNC_PORT
#define VNC_PORT 5900
#endif

/* Starts the server's task, which listens while the server is enabled. */
esp_err_t vnc_server_start(const char *name);
/* Ends every connection when the password changes or enabled turns false. */
void vnc_server_configure(bool enabled, const char *password);
/* NULL, or why the enabled server does not listen. */
const char *vnc_server_error(void);
