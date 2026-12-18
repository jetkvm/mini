/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>

#include "esp_http_server.h"

void storage_export_send(httpd_req_t *request, uint32_t epoch);
