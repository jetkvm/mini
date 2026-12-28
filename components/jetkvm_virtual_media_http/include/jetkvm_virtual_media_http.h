/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_http_server.h"

/* An upload that finds too little PSRAM calls close_idle_tls from its own task. */
esp_err_t jetkvm_virtual_media_http_register(
    httpd_handle_t server, void (*close_idle_tls)(uint32_t timeout_ms));
esp_err_t jetkvm_virtual_media_http_unregister(httpd_handle_t server);

void jetkvm_virtual_media_http_revoke_local(void);

void jetkvm_virtual_media_http_drain(httpd_handle_t server);
