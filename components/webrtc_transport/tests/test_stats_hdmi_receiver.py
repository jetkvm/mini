#!/usr/bin/env python3
"""Run the renderer of "hdmiReceiver" in /webrtc/stats with real cJSON, and
check that the full and the compact view both have it."""

from pathlib import Path
import re
import subprocess
import tempfile


COMPONENT = Path(__file__).resolve().parents[1]
REPO = COMPONENT.parents[1]
RENDERER = (COMPONENT / "webrtc_stats_json.c").read_text()
HEADER = (COMPONENT / "include" / "webrtc_transport.h").read_text()


def between(text, start, end):
    begin = text.index(start)
    return text[begin:text.index(end, begin)]


# Both views report it: the full one and the one that ?bitrate=1 selects,
# which the walk records each second; the recovery part is in the full one
# only.
full = between(RENDERER, "static esp_err_t stats_json_create(",
               "\nesp_err_t webrtc_stats_json_create(")
compact = RENDERER[RENDERER.index("esp_err_t webrtc_stats_json_create_bitrate("):]
assert full.count("add_hdmi_receiver(root, true);") == 1
assert compact.count("add_hdmi_receiver(root, false);") == 1

# The source is in place before the HTTP server, which serves the stats,
# starts: no request reads the pointer while main writes it.
MAIN = (REPO / "main" / "main.c").read_text()
registration = re.search(
    r"webrtc_transport_set_hdmi_receiver_source\(\s*"
    r"jetkvm_video_get_hdmi_receiver_stats\);", MAIN)
assert registration and len(re.findall(
    r"webrtc_transport_set_hdmi_receiver_source\(", MAIN)) == 1
assert registration.start() < MAIN.index("ESP_ERROR_CHECK(webrtc_transport_start());")

structure = re.search(
    r"typedef struct \{(?:(?!typedef struct).)*?\} webrtc_transport_hdmi_receiver_t;",
    HEADER, re.S)[0]


def function(signature):
    """The definition that starts with signature, to its closing brace."""
    start = RENDERER.index(signature)
    pos = RENDERER.index("{", start) + 1
    depth = 1
    while depth:
        depth += (RENDERER[pos] == "{") - (RENDERER[pos] == "}")
        pos += 1
    return RENDERER[start:pos] + "\n"


source_pointer = ("static void (*s_hdmi_receiver)"
                  "(webrtc_transport_hdmi_receiver_t *receiver);\n")
assert source_pointer in RENDERER
production = (
    function("static void add_u64(") +
    source_pointer +
    function("void webrtc_transport_set_hdmi_receiver_source(") +
    function("bool webrtc_stats_json_add_hdmi_recovery(") +
    function("static void add_hdmi_receiver(")
)

PREAMBLE = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
"""

CHECKS = r"""
static webrtc_transport_hdmi_receiver_t reported;
static void source(webrtc_transport_hdmi_receiver_t *receiver)
{
    *receiver = reported;
}
static char *render_view(bool recovery)
{
    cJSON *root = cJSON_CreateObject();
    assert(root);
    add_hdmi_receiver(root, recovery);
    char *json = cJSON_PrintUnformatted(root);
    assert(json);
    cJSON_Delete(root);
    return json;
}
static char *render(void) { return render_view(false); }
int main(void)
{
    /* Firmware without the video component's source. */
    char *json = render();
    assert(strcmp(json, "{\"hdmiReceiver\":null}") == 0);
    free(json);

    /* Before the capture task's first reads: no value that could be taken
     * for a receiver without a signal. */
    webrtc_transport_set_hdmi_receiver_source(source);
    json = render();
    assert(strcmp(json,
        "{\"hdmiReceiver\":{\"sysStatus\":null,\"statusAgeMs\":null,"
        "\"detect\":null,\"detectAgeMs\":null}}") == 0);
    free(json);

    /* A status without a detection yet: the receiver has the cable's +5 V
     * and a clock, and no sync. */
    reported = (webrtc_transport_hdmi_receiver_t) {
        .status_read = true, .sys_status = 0x0f, .cable_5v = true,
        .tmds_clock = true, .phy_pll = true, .phy_scdt = true, .sync = false,
        .status_age_ms = 480,
    };
    json = render();
    assert(strcmp(json,
        "{\"hdmiReceiver\":{\"sysStatus\":15,\"cable5v\":true,"
        "\"tmdsClock\":true,\"phyPll\":true,\"phyScdt\":true,\"sync\":false,"
        "\"statusAgeMs\":480,\"detect\":null,\"detectAgeMs\":null}}") == 0);
    free(json);

    /* A detection that is 60 days old beside a fresh status, as after a long
     * service video: the age does not wrap at 32 bits. */
    reported = (webrtc_transport_hdmi_receiver_t) {
        .status_read = true, .sys_status = 0x01, .cable_5v = true,
        .status_age_ms = 12,
        .detect_ran = true, .detect_result = "ESP_ERR_NOT_FOUND",
        .detect_age_ms = 5184000000ULL,
    };
    json = render();
    assert(strcmp(json,
        "{\"hdmiReceiver\":{\"sysStatus\":1,\"cable5v\":true,"
        "\"tmdsClock\":false,\"phyPll\":false,\"phyScdt\":false,"
        "\"sync\":false,\"statusAgeMs\":12,\"detect\":\"ESP_ERR_NOT_FOUND\","
        "\"detectedWidth\":0,\"detectedHeight\":0,\"detectedFps\":0,"
        "\"detectAgeMs\":5184000000}}") == 0);
    free(json);
    /* The full view adds the recovery: before any action, status change or
     * register read it has zeros, an empty list and nulls. */
    json = render_view(true);
    assert(strstr(json,
        "\"recovery\":{\"hpdPulses\":0,\"phyResets\":0,\"bridgeSetups\":0,"
        "\"manualSetups\":0,\"i2cFailures\":0,\"retry\":{\"armed\":false,"
        "\"pulses\":0,\"steps\":0,\"pulsesSpent\":false},"
        "\"signalAfter\":null},\"statusChanges\":{\"count\":0,\"last\":[]},"
        "\"registers\":null}}"));
    free(json);

    /* A unit whose picture came after the retry's first bridge setup, with
     * two status changes kept and the registers read 800 ms ago. */
    static const char *const names[] = {"SYS_STATUS", "HPD_CTL", "PHY_EN"};
    reported = (webrtc_transport_hdmi_receiver_t) {
        .status_read = true, .sys_status = 0x9f, .cable_5v = true,
        .tmds_clock = true, .phy_pll = true, .phy_scdt = true, .sync = true,
        .hpd_pulses = 5, .phy_resets = 1, .recovery_setups = 1,
        .manual_setups = 2, .i2c_failures = 7,
        .retry_armed = true, .retry_pulses = 5, .retry_steps = 2,
        .retry_pulses_spent = true,
        .signal_after = "bridgeSetup", .signal_after_pulses = 5,
        .signal_after_steps = 2, .signal_after_uptime_ms = 5184000123ULL,
        .status_change_count = 12, .status_change_len = 2,
        .status_changes = {{0x09, 451000}, {0x9f, 453500}},
        .register_count = 3, .register_names = names,
        .registers = {0x9f, 0x01, 0x01}, .registers_age_ms = 800,
    };
    json = render_view(true);
    assert(strstr(json,
        "\"recovery\":{\"hpdPulses\":5,\"phyResets\":1,\"bridgeSetups\":1,"
        "\"manualSetups\":2,\"i2cFailures\":7,\"retry\":{\"armed\":true,"
        "\"pulses\":5,\"steps\":2,\"pulsesSpent\":true},"
        "\"signalAfter\":{\"step\":\"bridgeSetup\",\"pulses\":5,\"steps\":2,"
        "\"uptimeMs\":5184000123}},"
        "\"statusChanges\":{\"count\":12,\"last\":[{\"sysStatus\":9,"
        "\"uptimeMs\":451000},{\"sysStatus\":159,\"uptimeMs\":453500}]},"
        "\"registers\":{\"ageMs\":800,\"values\":{\"SYS_STATUS\":159,"
        "\"HPD_CTL\":1,\"PHY_EN\":1}}}}"));
    free(json);

    /* The compact view stays as it was. */
    json = render();
    assert(!strstr(json, "recovery") && !strstr(json, "registers"));
    free(json);
    puts("hdmiReceiver in /webrtc/stats: PASS");
    return 0;
}
"""

with tempfile.TemporaryDirectory(prefix="webrtc-stats-hdmi-receiver-") as directory:
    temp = Path(directory)
    (temp / "test.c").write_text(PREAMBLE + structure + "\n" + production + CHECKS)
    cjson = REPO / "managed_components/espressif__cjson/cJSON"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                    "-I", str(cjson), str(temp / "test.c"), str(cjson / "cJSON.c"),
                    "-o", str(temp / "test"), "-lm"], check=True)
    subprocess.run([str(temp / "test")], check=True)
