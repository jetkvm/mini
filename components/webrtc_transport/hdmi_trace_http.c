#include "hdmi_trace_http.h"

#include <string.h>
#include "jetkvm_hdmi_trace.h"

extern const unsigned char trace_start[] asm("_binary_hdmi_trace_html_gz_start");
extern const unsigned char trace_end[] asm("_binary_hdmi_trace_html_gz_end");

esp_err_t hdmi_trace_page(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "frame-ancestors 'none'");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, (const char *)trace_start, trace_end - trace_start);
}

static esp_err_t write_chunk(void *ctx, const char *data, size_t size)
{
    return httpd_resp_send_chunk(ctx, data, size);
}

esp_err_t hdmi_trace_download(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=hdmi-trace.json");
    esp_err_t result = hdmi_trace_export(write_chunk, req);
    return result == ESP_OK ? httpd_resp_send_chunk(req, NULL, 0) : result;
}

static esp_err_t reply(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, message);
}

esp_err_t hdmi_trace_post(httpd_req_t *req)
{
    char header[2];
    /* The access guard validates Origin when present. Require it here. */
    if (!httpd_req_get_hdr_value_len(req, "Origin") ||
        httpd_req_get_hdr_value_str(req, "X-JetKVM-Trace", header, sizeof(header)) != ESP_OK ||
        strcmp(header, "1") != 0) {
        (void)reply(req, "403 Forbidden", "Use the HDMI switch test page.");
        return ESP_FAIL;
    }

    char body[6];
    size_t size = req->content_len;
    if (size != 3 && size != 5) {
        (void)reply(req, "400 Bad Request", "Invalid action.");
        return ESP_FAIL;
    }
    for (size_t read = 0; read < size;) {
        int n = httpd_req_recv(req, body + read, size - read);
        if (n <= 0) return ESP_FAIL;
        read += n;
    }
    static const char *const labels[] = {"clean", "noise", "blank"};
    for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i) {
        if (size == 5 && memcmp(body, labels[i], size) == 0) {
            hdmi_trace_record((hdmi_trace_event_t){.event = labels[i]});
            return reply(req, "200 OK", "OK");
        }
    }

    hdmi_trace_action_t action = HDMI_TRACE_NONE;
    if (size == 3) {
        if (memcmp(body, "csi", 3) == 0) action = HDMI_TRACE_CSI;
        else if (memcmp(body, "phy", 3) == 0) action = HDMI_TRACE_PHY;
        else if (memcmp(body, "ana", 3) == 0) action = HDMI_TRACE_ANALOG;
    }
    if (action == HDMI_TRACE_NONE) {
        return reply(req, "400 Bad Request", "Invalid action.");
    }
    switch (hdmi_trace_request(action)) {
    case ESP_OK:
        return reply(req, "200 OK", "OK");
    case ESP_ERR_INVALID_STATE:
        return reply(req, "409 Conflict",
                     "Capture is inactive or the video mode changed. Wait for a stable signal and try again.");
    case ESP_ERR_NOT_SUPPORTED:
        return reply(req, "409 Conflict", "The HDMI receiver is recovering or does not support this action. Wait a few seconds, then try again.");
    case ESP_ERR_NOT_FINISHED:
        return reply(req, "409 Conflict", "A recovery action is still running. Check the picture in a few seconds.");
    case ESP_ERR_TIMEOUT:
        return reply(req, "503 Service Unavailable", "The video task is busy. Try again in a few seconds.");
    default:
        return reply(req, "503 Service Unavailable", "The recovery action failed. Mark the picture and download the trace.");
    }
}
