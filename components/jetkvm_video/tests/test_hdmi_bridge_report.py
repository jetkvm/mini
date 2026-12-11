#!/usr/bin/env python3
"""Run the capture task's bridge fault path against a TC358743 mock that loses
its setup, stops answering and answers again, and read the bridge lines of
the video debugging information after each step: the setups that worked, the
resets after a fault, and the step, error and uptime of the last fault."""

from pathlib import Path
import re
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]
components = component.parent
video = (component / "jetkvm_video.c").read_text()
bridge = (components / "jetkvm_hdmi_bridge/jetkvm_hdmi_bridge.c").read_text()
bridge_header = (
    components / "jetkvm_hdmi_bridge/include/jetkvm_hdmi_bridge.h").read_text()
transport_header = (
    components / "webrtc_transport/include/webrtc_transport.h").read_text()
adapters = (
    components / "webrtc_transport/webrtc_transport_rpc_adapters.c").read_text()


def function(source, signature):
    """The definition that starts with signature, to its closing brace."""
    start = re.search(re.escape(signature) + r"[^;{]*\{", source).start()
    pos = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[start:pos] + "\n"


def structure(source, name):
    return re.search(
        r"typedef struct \{(?:(?!typedef struct).)*?\} " + name + ";",
        source, re.S)[0] + "\n"


def define(name):
    return re.search(rf"#define {name}\b.*\n", video)[0]


production = "".join([
    structure(bridge_header, "tc358743_timings_t"),
    structure(transport_header, "webrtc_transport_hdmi_receiver_t"),
    define("HDMI_BRIDGE_SETUP_CHECK_MS"),
    define("HDMI_STATUS_CHANGES"),
    re.search(r"#define TC_DIAG_REGISTER_COUNT.*\n", bridge_header)[0],
    define("HDMI_BRIDGE_SILENT_CHECKS"),
    re.search(r"^static const uint32_t TC358743_REFCLK_HZ = .*\n", video,
              re.M)[0],
    video[video.index("static portMUX_TYPE s_hdmi_receiver_mux"):
          video.index("static void video_update_hdmi_connection(")],
    function(video, "static const char *video_recovery_step_name("),
    function(video, "void jetkvm_video_get_hdmi_receiver_stats("),
    function(bridge, "esp_err_t tc_setup_lost("),
    function(video, "static void video_count_bridge_setup("),
    function(video, "static esp_err_t hdmi_bridge_reset("),
    function(video, "static void hdmi_bridge_fault("),
    function(video, "static void hdmi_bridge_setup_check("),
    function(adapters, "static int hdmi_bridge_log_status("),
])

preamble = r'''
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hdmi_bridge_fault.h"
#include "hdmi_hpd_retry.h"
#include "tc358743_regs.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_TIMEOUT 0x107
#define FIFOCTL_AFTER_RESET 0x0010
#define TAG "test"
#define ESP_LOGE(tag, ...) ((void)(tag))
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) ((void)(mux))
static const char *esp_err_to_name(esp_err_t error)
{
    return error == ESP_OK ? "ESP_OK" :
           error == ESP_ERR_INVALID_STATE ? "ESP_ERR_INVALID_STATE" :
           error == ESP_ERR_TIMEOUT ? "ESP_ERR_TIMEOUT" : "?";
}
static int64_t now_us;
static int64_t esp_timer_get_time(void) { return now_us; }
static uint32_t tc_i2c_failures(void) { return 0; }
static const char *const tc_diag_register_names[1];

typedef struct {
    uint32_t fifo_level;
    const char *log_tag;
} jetkvm_hdmi_bridge_t;
typedef struct {
    jetkvm_hdmi_bridge_t bridge;
    hdmi_bridge_fault_t bridge_fault;
    uint32_t bridge_silent_checks;
} app_ctx_t;

/* The chip: its FIFOCTL register, and whether it answers on I2C. */
static uint32_t fifoctl;
static bool answers = true;
static esp_err_t tc_read_reg(jetkvm_hdmi_bridge_t *ctx, uint16_t reg,
                             int size, uint32_t *value)
{
    (void)ctx;
    assert(reg == FIFOCTL && size == 2);
    if (!answers) return ESP_ERR_TIMEOUT;
    *value = fifoctl;
    return ESP_OK;
}
static void tc_hw_reset(jetkvm_hdmi_bridge_t *ctx)
{
    (void)ctx;
    fifoctl = FIFOCTL_AFTER_RESET;
}
static esp_err_t tc_probe_chip(jetkvm_hdmi_bridge_t *ctx)
{
    (void)ctx;
    return answers ? ESP_OK : ESP_ERR_TIMEOUT;
}
typedef struct { int preset; } p4_edid_descriptor_t;
static int p4_edid_control_applied_preset(void) { return 1; }
static const p4_edid_descriptor_t *p4_edid_descriptor(int preset)
{
    static const p4_edid_descriptor_t descriptor = {1};
    assert(preset == 1);
    return &descriptor;
}
static esp_err_t tc_initial_setup(jetkvm_hdmi_bridge_t *ctx,
                                  uint32_t refclk_hz,
                                  const p4_edid_descriptor_t *edid)
{
    assert(refclk_hz == 27000000 && edid != NULL);
    if (!answers) return ESP_ERR_TIMEOUT;
    fifoctl = ctx->fifo_level = TC358743_FIFO_LEVEL;
    return ESP_OK;
}
'''

checks = r'''
#define S(n) ((int64_t)(n) * 1000000)

static app_ctx_t ctx;
static int64_t next_check_us;

/* The capture loop's passes: a due setup while the bridge has a fault, the
 * setup check otherwise. */
static void run_until(int64_t end_us)
{
    for (; now_us < end_us; now_us += 50000) {
        if (!ctx.bridge_fault.faulted) {
            hdmi_bridge_setup_check(&ctx, &next_check_us);
            continue;
        }
        if (!hdmi_bridge_fault_setup_due(&ctx.bridge_fault, now_us)) continue;
        const esp_err_t ret = hdmi_bridge_reset(&ctx);
        hdmi_bridge_fault_setup_done(&ctx.bridge_fault, now_us, ret == ESP_OK);
        if (ret == ESP_OK) ctx.bridge_silent_checks = 0;
    }
}

static void expect(const char *expected)
{
    webrtc_transport_hdmi_receiver_t receiver = {0};
    jetkvm_video_get_hdmi_receiver_stats(&receiver);
    char text[256];
    const int written = hdmi_bridge_log_status(text, sizeof(text), &receiver);
    assert(written > 0 && (size_t)written < sizeof(text));
    if (strcmp(text, expected) != 0) {
        fprintf(stderr, "at %" PRId64 " us:\n%s\nexpected:\n%s\n", now_us, text, expected);
        assert(false);
    }
}

int main(void)
{
    ctx.bridge.log_tag = "test";
    expect("\nhdmi-bridge: setups=0 fault-resets=0\n"
           "hdmi-bridge-last-fault: none");

    /* The setup at boot, as the capture task does it. */
    tc_hw_reset(&ctx.bridge);
    const esp_err_t boot = tc_initial_setup(&ctx.bridge, TC358743_REFCLK_HZ,
                                            p4_edid_descriptor(1));
    video_count_bridge_setup(false, boot);
    ctx.bridge_fault.up_since_us = 1;
    run_until(S(10));
    expect("\nhdmi-bridge: setups=1 fault-resets=0\n"
           "hdmi-bridge-last-fault: none");

    /* The chip goes back to its reset values; the check at 10 s finds it.
     * A failed access before the reset adds no fault. */
    fifoctl = FIFOCTL_AFTER_RESET;
    run_until(S(10) + 1);
    assert(ctx.bridge_fault.faulted);
    hdmi_bridge_fault(&ctx, "stream stop", ESP_ERR_TIMEOUT);
    expect("\nhdmi-bridge: setups=1 fault-resets=0\n"
           "hdmi-bridge-last-fault: uptime-s=10 age-s=0 "
           "error=ESP_ERR_INVALID_STATE "
           "reason=\"the bridge has its reset values\"");
    run_until(S(12));
    expect("\nhdmi-bridge: setups=2 fault-resets=1\n"
           "hdmi-bridge-last-fault: uptime-s=10 age-s=2 "
           "error=ESP_ERR_INVALID_STATE "
           "reason=\"the bridge has its reset values\"");

    /* The chip stops answering at 200 s; the third silent check, at 202 s,
     * raises the fault. Setups at 202, 203, 205 and 210 s fail; the chip
     * answers again from 215 s, so the one at 220 s works. */
    run_until(S(200));
    answers = false;
    run_until(S(215));
    expect("\nhdmi-bridge: setups=2 fault-resets=5\n"
           "hdmi-bridge-last-fault: uptime-s=202 age-s=13 "
           "error=ESP_ERR_TIMEOUT reason=\"no answer\"");
    answers = true;
    run_until(S(230));
    expect("\nhdmi-bridge: setups=3 fault-resets=6\n"
           "hdmi-bridge-last-fault: uptime-s=202 age-s=28 "
           "error=ESP_ERR_TIMEOUT reason=\"no answer\"");

    /* A reset of the health check, without a fault: one more setup. */
    assert(!ctx.bridge_fault.faulted);
    assert(hdmi_bridge_reset(&ctx) == ESP_OK);
    expect("\nhdmi-bridge: setups=4 fault-resets=6\n"
           "hdmi-bridge-last-fault: uptime-s=202 age-s=28 "
           "error=ESP_ERR_TIMEOUT reason=\"no answer\"");
    puts("HDMI bridge report: lost setup, silent bridge, failed and working "
         "setups, health-check reset: PASS");
}
'''

with tempfile.TemporaryDirectory(prefix="video-hdmi-bridge-report-") as directory:
    path = Path(directory)
    (path / "test.c").write_text(preamble + production + checks)
    subprocess.run([
        "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
        "-fsanitize=address,undefined", "-I", str(component),
        "-I", str(components / "jetkvm_hdmi_bridge"),
        str(path / "test.c"), "-o", str(path / "test"),
    ], check=True)
    subprocess.run([str(path / "test")], check=True)
