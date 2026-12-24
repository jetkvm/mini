#!/usr/bin/env python3
"""Exercise the diagnostic POST, capture task mailbox and streaming export."""

import json
from pathlib import Path
import subprocess
import tempfile

video = Path(__file__).resolve().parents[1]
transport = video.parent / 'webrtc_transport'
capture = (video / 'jetkvm_video.c').read_text()
start = capture.index('static esp_err_t trace_service(app_ctx_t *ctx)\n{')
service = capture[start:capture.index('\n}', start) + 2]
start = capture.index('static esp_err_t tc_capture_one_with_rearms(')
service += capture[start:capture.index('\n}', start) + 2]

source = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_INVALID_SIZE 1
#define ESP_ERR_TIMEOUT 2
#define ESP_ERR_INVALID_STATE 3
#define ESP_ERR_NOT_FINISHED 4
#define ESP_ERR_NOT_SUPPORTED 5
#define ESP_LOGW(...) ((void)0)
#define ESP_ERROR_CHECK(call) assert((call) == ESP_OK)
#define EXT_RAM_BSS_ATTR
#define pdMS_TO_TICKS(t) (t)
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) assert(!(*(m))++)
#define portEXIT_CRITICAL(m) assert(!(--*(m)))
static int64_t now;
static int64_t esp_timer_get_time(void) { return now; }
static void vTaskDelay(int ticks);
#include "hdmi_trace.c"

typedef struct { size_t content_len; const char *body; int status; } httpd_req_t;
static bool origin = true, header = true;
static int httpd_req_get_hdr_value_len(httpd_req_t *r, const char *name)
{ (void)r; assert(!strcmp(name, "Origin")); return origin ? 20 : 0; }
static int httpd_req_get_hdr_value_str(httpd_req_t *r, const char *name, char *out, size_t n)
{ (void)r; assert(!strcmp(name, "X-JetKVM-Trace") && n >= 2); strcpy(out,"1"); return header ? ESP_OK : ESP_FAIL; }
static int httpd_req_recv(httpd_req_t *r, char *p, size_t n)
{ assert(n); *p = *r->body++; return 1; }
#define httpd_resp_set_status(req, status_str) ((req)->status = atoi(status_str))
#define httpd_resp_set_type(req, type) ((void)(req))
#define httpd_resp_set_hdr(req, name, value) ((void)(req))
#define httpd_resp_send(req, data, size) ((void)(req), 0)
#define httpd_resp_sendstr(req, text) ((void)(text), 0)
static int httpd_resp_send_chunk(void *r, const char *data, size_t n)
{ (void)r; assert(!s_lock); if (n) fwrite(data, 1, n, stdout); return ESP_OK; }
#include <stdlib.h>
#include "hdmi_trace_http.c"

typedef int tc358743_timings_t;
typedef struct { int cam, bridge, active_timings; bool preview_only_active; } app_ctx_t;
static app_ctx_t ctx = {.cam = 1, .active_timings = 1920};
static int width = 1920, csi, phy, analog, analog_result;
static bool s_capture_suspended;
static void trace_receiver(app_ctx_t *c, bool force) { (void)c; (void)force; }
static int tc_reset_phy(int *bridge) { assert(bridge == &ctx.bridge); ++phy; return ESP_OK; }
static int tc_restore_analog(int *bridge, uint32_t *before, uint32_t *after)
{ assert(bridge == &ctx.bridge); ++analog; *before = 0x30; *after = 0x31; return analog_result; }
static int video_detect_timings(int *bridge, int *out) { (void)bridge; *out = width; return ESP_OK; }
static bool timings_equal(int *a, int *b) { return *a == *b; }
static int csi_restart_rx_phase(app_ctx_t *c, int n, const char *s)
{ assert(c == &ctx && s); if (!n) ++csi; return ESP_OK; }
static int tc_capture_one(app_ctx_t *c) { (void)c; now += 500000; return ESP_ERR_TIMEOUT; }
''' + service + r'''

static bool stalled, recovering, locking;
static void vTaskDelay(int ticks)
{
    assert(!s_lock);
    now += ticks * 1000;
    if (recovering) hdmi_trace_bridge_unavailable(true);
    else if (locking) assert(tc_capture_one_with_rearms(&ctx, 8, "candidate-lock") == ESP_ERR_TIMEOUT);
    else if (!stalled) trace_service(&ctx);
}
static int post(const char *body, size_t n)
{
    httpd_req_t req = {.body = body, .content_len = n};
    hdmi_trace_post(&req);
    return req.status;
}
static int slow_write(void *arg, const char *data, size_t n)
{
    if (!*(bool *)arg) {
        *(bool *)arg = true;
        hdmi_trace_record((hdmi_trace_event_t){.event = "new"});
    }
    return httpd_resp_send_chunk(NULL, data, n);
}
int main(void)
{
    origin = false;
    assert(post("phy",3) == 403);
    origin = true;
    header = false;
    assert(post("phy",3) == 403);
    header = true;
    assert(post("phy\0x",5) == 400 && post("noise!",6) == 400);
    assert(post("clean",5) == 200);
    now += 3700000;
    assert(post("noise",5) == 200);
    width = 959;
    assert(post("csi",3) == 409 && !csi && !phy);
    width = 1920;
    assert(post("csi",3) == 200 && csi == 1 && !phy);
    ctx.cam = 0;
    assert(post("blank",5) == 200 && post("csi",3) == 409);
    assert(post("phy",3) == 200 && phy == 1 && csi == 1);
    stalled = true;
    assert(post("phy",3) == 503);
    trace_service(&ctx);
    assert(phy == 1);
    recovering = true;
    int64_t requested = now;
    assert(post("phy",3) == 409 && now - requested < 100000);
    assert(post("csi",3) == 409);
    recovering = false;
    hdmi_trace_bridge_unavailable(false);
    ctx.cam = 1;
    locking = true;
    assert(post("phy",3) == 200 && phy == 2);
    assert(post("ana",3) == 200 && analog == 1 && phy == 2 && csi == 1);
    locking = stalled = false;
    analog_result = ESP_ERR_NOT_SUPPORTED;
    assert(post("ana",3) == 409 && analog == 2);
    stalled = true;
    assert(post("ana",3) == 503 && analog == 2);
    assert(hdmi_trace_download(NULL) == ESP_OK);
    for (unsigned i = 0; i < TRACE_ROWS + 8; ++i) {
        hdmi_trace_record((hdmi_trace_event_t){
            .event = "capture", .fields = "frames,errors",
            .values = {i, UINT32_MAX},
        });
    }
    bool sent = false;
    assert(hdmi_trace_export(slow_write, &sent) == ESP_OK);
}
'''

with tempfile.TemporaryDirectory() as temp:
    folder = Path(temp)
    (folder / 'freertos').mkdir()
    for header in ['esp_err.h', 'esp_attr.h', 'esp_timer.h', 'esp_http_server.h',
                   'freertos/FreeRTOS.h', 'freertos/task.h']:
        (folder / header).touch()
    unit = folder / 'trace.c'
    unit.write_text(source)
    binary = folder / 'trace'
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-I', folder, '-I', video, '-I', video/'include',
                    '-I', transport, unit, '-o', binary], check=True)
    data = subprocess.check_output([binary], text=True)
    decoder = json.JSONDecoder()
    trace, end = decoder.raw_decode(data)
    rolled = json.loads(data[end:])
    rows = trace['events']
    assert [row['event'] for row in rows] == [
        'clean', 'noise', 'manualCsi', 'manualCsiResult', 'manualCsi',
        'manualCsiResult', 'blank', 'manualCsi', 'manualCsiResult',
        'manualPhy', 'manualPhyResult', 'manualPhyExpired', 'manualPhy', 'manualPhyResult',
        'manualAnalog', 'analogControl', 'manualAnalogResult',
        'manualAnalog', 'manualAnalogResult', 'manualAnalogExpired']
    assert rows[1]['ms'] - rows[0]['ms'] == 3700
    assert [row['result'] for row in rows if row['event'].endswith('Result')] == [3, 0, 3, 0, 0, 0, 5]
    control = next(row for row in rows if row['event'] == 'analogControl')
    assert (control['before'], control['after']) == (0x30, 0x31)
    assert rolled['overwrittenDuringDownload'] == 1
    assert rolled['dropped'] == len(rows) + 8
    assert [row['frames'] for row in rolled['events']] == list(range(9, 1032))
    assert rolled['events'][-1]['errors'] == 4294967295
print("HDMI trace: controls, separate resets, stale requests and live ring rollover: PASS")
