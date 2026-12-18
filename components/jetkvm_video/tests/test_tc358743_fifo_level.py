#!/usr/bin/env python3
"""The TC358743 FIFO level suits every mode the EDID offers.

Builds the real tc358743_fifo_level() on the host and checks, for the modes of
tools/edid/generate_presets.py at the capture candidate's CSI rate, that the
level lies between what the transmitter needs so as not to run the FIFO empty
and the length of the line, that the modes the fixed level was chosen for keep
it, and that the capture path writes the level for the detected timings.

Then runs the real tc_set_fifo_level() and tc_setup_lost() against a FIFOCTL
register: the level of a mode must not read as a lost setup, and a bridge
that went back to its reset value must.
"""

from pathlib import Path
import re
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[3]
bridge = (ROOT / "components/jetkvm_hdmi_bridge/jetkvm_hdmi_bridge.c").read_text()
regs = (ROOT / "components/jetkvm_hdmi_bridge/tc358743_regs.h").read_text()
video = (ROOT / "components/jetkvm_video/jetkvm_video.c").read_text()


def extract_function(text, signature):
    start = text.index(signature)
    opening = text.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end] + "\n"


def define(name):
    match = re.search(rf"#define {name}\b.*\n", regs)
    assert match, name
    return match.group(0)


# The definition, not the forward declaration.
streaming = extract_function(video[video.rindex("static esp_err_t tc_start_streaming("):],
                             "static esp_err_t tc_start_streaming(")
assert streaming.index("tc_set_csi(") < streaming.index("tc_set_fifo_level(")

# name, active width, pixel clock in kHz; the candidate sends 2 x 594 Mbps.
MODES = [
    ("1920x1080p30", 1920, 74250, True), ("1280x720p60", 1280, 74250, True),
    ("1280x720p30", 1280, 74250, True), ("1024x768p30", 1024, 30000, True),
    ("1280x800p30", 1280, 39000, True), ("1280x1024p30", 1280, 50000, True),
    ("1440x900p30", 1440, 49250, True), ("1680x1050p30", 1680, 67750, True),
    ("800x600p60", 800, 40000, False), ("640x480p60", 640, 25175, False),
]
cases = "\n".join(
    f'    check("{name}", {width}U, {clock}000ULL, {"true" if fixed else "false"});'
    for name, width, clock, fixed in MODES)

PROGRAM = f"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
{define("TC358743_FIFO_LEVEL")}{define("TC358743_FIFO_LEVEL_MAX")}{define("TC358743_FIFO_MARGIN")}
{extract_function(bridge, "uint32_t tc358743_fifo_level(")}
static void check(const char *name, uint32_t width, uint64_t clock, bool fixed)
{{
    const uint64_t csi = 2ULL * 594000000ULL;
    const uint32_t level = tc358743_fifo_level(width, clock, csi);
    const uint32_t line = width / 2U;
    const uint64_t input = clock * 16U;
    const uint32_t needed = csi > input ? (uint32_t)((line * (csi - input) + csi - 1U) / csi) : 0U;
    if (level < needed || level >= line || level > TC358743_FIFO_LEVEL_MAX ||
        fixed != (level == TC358743_FIFO_LEVEL)) {{
        printf("%s: level %u, needed %u, line %u\\n", name, (unsigned)level, (unsigned)needed,
               (unsigned)line);
        assert(false);
    }}
}}
int main(void)
{{
{cases}
    return 0;
}}
"""

with tempfile.TemporaryDirectory(prefix="tc358743-fifo-") as directory:
    source_path = Path(directory) / "test.c"
    binary = Path(directory) / "test"
    source_path.write_text(PROGRAM)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                    str(source_path), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("TC358743 FIFO level: between need and line length for every EDID mode: OK")

header = (ROOT / "components/jetkvm_hdmi_bridge/include/jetkvm_hdmi_bridge.h").read_text()
timings_type = re.search(r"typedef struct \{[^}]*\} tc358743_timings_t;\n", header)
assert timings_type
setup = extract_function(bridge, "esp_err_t tc_initial_setup(")
bridge_selection = bridge[bridge.index("typedef enum {\n    BRIDGE_UNKNOWN"):
                          bridge.index("bool tc_bridge_is_lt7911exs(")]
assert "tc_write_fifo_level(ctx, TC358743_FIFO_LEVEL)" in setup
assert "FIFOCTL" not in setup

# name, active width and height, total width and height, frames a second.
SETUP_CHECK_MODES = [
    ("640x480p60", 640, 480, 800, 525, 60), ("800x600p60", 800, 600, 1056, 628, 60),
    ("1280x720p60", 1280, 720, 1650, 750, 60), ("1920x1080p30", 1920, 1080, 2200, 1125, 30),
]
setup_check_cases = "\n".join(
    f'    mode("{name}", (tc358743_timings_t) {{.width = {w}, .height = {h}, '
    f'.frame_width = {tw}, .frame_height = {th}, .fps = {fps}}});'
    for name, w, h, tw, th, fps in SETUP_CHECK_MODES)

SETUP_CHECK = f"""
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_LOGI(tag, ...) ((void)(tag))
#define FIFOCTL 0x0006
#define FIFOCTL_AFTER_RESET 0x0010
#define TC358743_LANES 2
{define("TC358743_FIFO_LEVEL")}{define("TC358743_FIFO_LEVEL_MAX")}{define("TC358743_FIFO_MARGIN")}
{timings_type.group(0)}
typedef struct {{
    uint32_t fifo_level;
    const char *log_tag;
}} jetkvm_hdmi_bridge_t;

static uint32_t fifoctl = FIFOCTL_AFTER_RESET;
static bool write_fails;

static esp_err_t tc_write_reg(jetkvm_hdmi_bridge_t *ctx, uint16_t reg, int size, uint32_t value)
{{
    (void)ctx;
    assert(reg == FIFOCTL && size == 2);
    if (write_fails) {{
        return ESP_FAIL;
    }}
    fifoctl = value;
    return ESP_OK;
}}

static esp_err_t tc_read_reg(jetkvm_hdmi_bridge_t *ctx, uint16_t reg, int size, uint32_t *value)
{{
    (void)ctx;
    assert(reg == FIFOCTL && size == 2);
    *value = fifoctl;
    return ESP_OK;
}}

static esp_err_t lt7911exs_setup_lost(jetkvm_hdmi_bridge_t *ctx, bool *lost)
{{
    (void)ctx;
    (void)lost;
    abort();
}}

{bridge_selection}
{extract_function(bridge, "uint32_t tc358743_fifo_level(")}
{extract_function(bridge, "static esp_err_t tc_write_fifo_level(")}
{extract_function(bridge, "esp_err_t tc_set_fifo_level(")}
{extract_function(bridge, "esp_err_t tc_setup_lost(")}

static jetkvm_hdmi_bridge_t bridge = {{.log_tag = "test"}};

static bool lost(void)
{{
    bool result = false;
    assert(tc_setup_lost(&bridge, &result) == ESP_OK);
    return result;
}}

static void mode(const char *name, tc358743_timings_t timings)
{{
    assert(tc_write_fifo_level(&bridge, TC358743_FIFO_LEVEL) == ESP_OK);
    assert(tc_set_fifo_level(&bridge, &timings, 594000000U) == ESP_OK);
    if (lost()) {{
        printf("%s: FIFOCTL %u reads as a lost setup\\n", name, (unsigned)fifoctl);
        assert(false);
    }}
    fifoctl = FIFOCTL_AFTER_RESET;
    if (!lost()) {{
        printf("%s: a bridge at its reset value does not read as lost\\n", name);
        assert(false);
    }}
}}

int main(void)
{{
    assert(tc_write_fifo_level(&bridge, TC358743_FIFO_LEVEL) == ESP_OK);
    assert(!lost());
{setup_check_cases}

    /* A level write that fails leaves the old level in the register. */
    assert(tc_write_fifo_level(&bridge, TC358743_FIFO_LEVEL) == ESP_OK);
    write_fails = true;
    assert(tc_set_fifo_level(&bridge, &(tc358743_timings_t) {{.width = 640, .height = 480,
        .frame_width = 800, .frame_height = 525, .fps = 60}}, 594000000U) == ESP_FAIL);
    assert(!lost());
    return 0;
}}
"""

with tempfile.TemporaryDirectory(prefix="tc358743-setup-check-") as directory:
    source_path = Path(directory) / "test.c"
    binary = Path(directory) / "test"
    source_path.write_text(SETUP_CHECK)
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2",
                    str(source_path), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("TC358743 setup check: a mode's FIFO level is not a lost setup, a reset value is: OK")
