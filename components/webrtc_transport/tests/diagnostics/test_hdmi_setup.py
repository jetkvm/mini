#!/usr/bin/env python3
"""Run GET /diagnostics/hdmi?action=setup through the production handler and
the video component's request function: it asks the capture task for one
bridge setup, refuses during an OTA install, and leaves the bundle route as
it was."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[4]
diagnostics = (root / 'components/webrtc_transport/diagnostics.c').read_text()
video = (root / 'components/jetkvm_video/jetkvm_video.c').read_text()


def function(source, signature):
    start = source.index(signature)
    pos = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[start:pos] + '\n'


production = (
    'static volatile bool s_capture_suspended;\n'
    'static volatile bool s_hdmi_setup_requested;\n' +
    function(video, 'esp_err_t jetkvm_video_request_hdmi_setup(') +
    diagnostics[diagnostics.index('static esp_err_t (*s_hdmi_setup)(void);'):
                diagnostics.index('static esp_err_t diagnostics_download(')] +
    function(diagnostics, 'esp_err_t diagnostics_handler(')
)

prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_SUPPORTED 0x106
#define HTTPD_404_NOT_FOUND 404
typedef struct { const char *uri; char status[32]; char body[256]; int downloads; } httpd_req_t;
static esp_err_t httpd_req_get_url_query_str(httpd_req_t *req, char *buf, size_t len)
{
    const char *query = strchr(req->uri, '?');
    if (!query || strlen(query + 1) >= len) return ESP_ERR_NOT_FOUND;
    strcpy(buf, query + 1);
    return ESP_OK;
}
static esp_err_t httpd_query_key_value(const char *query, const char *key, char *value, size_t len)
{
    const size_t key_len = strlen(key);
    if (strncmp(query, key, key_len) != 0 || query[key_len] != '=' ||
        strlen(query + key_len + 1) >= len) return ESP_ERR_NOT_FOUND;
    strcpy(value, query + key_len + 1);
    return ESP_OK;
}
static void httpd_resp_set_status(httpd_req_t *req, const char *status) { snprintf(req->status, sizeof(req->status), "%s", status); }
static void httpd_resp_set_type(httpd_req_t *req, const char *type) { (void)req; (void)type; }
static void httpd_resp_set_hdr(httpd_req_t *req, const char *k, const char *v) { (void)req; (void)k; (void)v; }
static esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *text) { snprintf(req->body, sizeof(req->body), "%s", text); return ESP_OK; }
static esp_err_t httpd_resp_send_err(httpd_req_t *req, int code, const char *text)
{ snprintf(req->status, sizeof(req->status), "%d", code); snprintf(req->body, sizeof(req->body), "%s", text); return ESP_OK; }
static esp_err_t diagnostics_download(httpd_req_t *req) { req->downloads++; return ESP_OK; }
'''

main = r'''
static httpd_req_t get(const char *uri)
{
    httpd_req_t req = {.uri = uri};
    assert(diagnostics_handler(&req) == ESP_OK);
    return req;
}

int main(void)
{
    /* Firmware without the video component's handler. */
    httpd_req_t req = get("/diagnostics/hdmi?action=setup");
    assert(strcmp(req.status, "500 Internal Server Error") == 0);
    assert(strncmp(req.body, "Nothing changed", 15) == 0);

    webrtc_transport_set_hdmi_setup_handler(jetkvm_video_request_hdmi_setup);
    req = get("/diagnostics/hdmi?action=setup");
    assert(strcmp(req.status, "200 OK") == 0 && s_hdmi_setup_requested);
    assert(strstr(req.body, "sets its HDMI receiver up again now"));

    /* During an OTA install nothing is asked for. */
    s_hdmi_setup_requested = false;
    s_capture_suspended = true;
    req = get("/diagnostics/hdmi?action=setup");
    assert(strcmp(req.status, "409 Conflict") == 0 && !s_hdmi_setup_requested);
    s_capture_suspended = false;

    /* Without the action, or with another, nothing is asked for. */
    static const char *const refused[] = {
        "/diagnostics/hdmi", "/diagnostics/hdmi?action=reset",
        "/diagnostics/hdmi?setup", "/diagnostics/hdmi?action=setupx"};
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        req = get(refused[i]);
        assert(strcmp(req.status, "400 Bad Request") == 0 && !s_hdmi_setup_requested);
    }

    /* The bundle keeps its address, with or without a query; other paths
     * under it are not found. */
    req = get("/diagnostics");
    assert(req.downloads == 1);
    req = get("/diagnostics?x=1");
    assert(req.downloads == 1);
    req = get("/diagnostics/hdmi2?action=setup");
    assert(strcmp(req.status, "404") == 0 && !s_hdmi_setup_requested);
    puts("GET /diagnostics/hdmi?action=setup: asks once, refuses during OTA: PASS");
}
'''

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / 'test.c').write_text(prefix + production + main)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
