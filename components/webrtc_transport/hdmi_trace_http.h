#pragma once

#include "esp_http_server.h"

esp_err_t hdmi_trace_page(httpd_req_t *req);
esp_err_t hdmi_trace_post(httpd_req_t *req);
esp_err_t hdmi_trace_download(httpd_req_t *req);
