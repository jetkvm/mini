#!/usr/bin/env python3
from pathlib import Path
import subprocess
import tempfile

components = Path(__file__).resolve().parents[2]
bridge = (components / "jetkvm_hdmi_bridge/jetkvm_hdmi_bridge.c").read_text()


def function(source, signature):
    start = source.index(signature)
    pos = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[start:pos]


production = "\n".join([
    bridge[bridge.index("typedef enum {\n    BRIDGE_UNKNOWN"):
           bridge.index("bool tc_bridge_is_lt7911exs(")],
    function(bridge, "bool tc_bridge_is_lt7911exs("),
    function(bridge, "static bool tc_find_lt7911exs("),
    function(bridge, "void tc_hw_reset("),
])

preamble = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "tc358743_regs.h"
#include "lt7911exs_regs.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NOT_FOUND 1
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_ERROR_CHECK(x) assert((x) == ESP_OK)
#define pdMS_TO_TICKS(ms) (ms)
typedef struct { int i2c_bus; const char *log_tag; } jetkvm_hdmi_bridge_t;

/* The board: which bridge it carries, and RESETN. An LT7911EXS answers on
 * I2C only while its firmware runs; a reset stops the firmware, and it runs
 * again LT_BOOT_MS after RESETN goes high. */
typedef enum { BOARD_EMPTY, BOARD_TC358743, BOARD_LT7911EXS } board_t;
static board_t board;
static bool lt_firmware_runs;
static int rst_level;
static unsigned resets, ms_high, ms_waited;
static unsigned attaches, lt_resets, input_resets, lt_probes;

static esp_err_t gpio_set_level(int pin, int level)
{
    assert(pin == TC358743_RST);
    if (rst_level && !level) {
        resets++;
        lt_firmware_runs = false;
    }
    if (!rst_level && level) {
        ms_high = 0;
    }
    rst_level = level;
    return ESP_OK;
}
static void vTaskDelay(unsigned ms)
{
    ms_waited += ms;
    if (!rst_level) {
        return;
    }
    ms_high += ms;
    if (board == BOARD_LT7911EXS && ms_high >= LT_BOOT_MS) {
        lt_firmware_runs = true;
    }
}
static esp_err_t i2c_master_probe(int bus, uint16_t address, int timeout_ms)
{
    (void)bus;
    (void)timeout_ms;
    bool answers = false;
    if (address == LT7911EXS_I2C_ADDR) {
        lt_probes++;
        answers = board == BOARD_LT7911EXS && lt_firmware_runs;
    } else {
        assert(address == TC358743_I2C_ADDR);
        answers = board == BOARD_TC358743 && rst_level;
    }
    return answers ? ESP_OK : ESP_ERR_NOT_FOUND;
}
static void lt7911exs_attach(jetkvm_hdmi_bridge_t *ctx) { (void)ctx; attaches++; }
static void lt7911exs_hw_reset(jetkvm_hdmi_bridge_t *ctx) { (void)ctx; lt_resets++; }
static void lt7911exs_input_bridge_reset(void) { input_resets++; }
'''

checks = r'''
static jetkvm_hdmi_bridge_t ctx = {.log_tag = "test"};

static void power_on(board_t carried, bool firmware_runs)
{
    board = carried;
    lt_firmware_runs = firmware_runs;
    rst_level = 1;
    resets = ms_high = ms_waited = 0;
    attaches = lt_resets = input_resets = lt_probes = 0;
    s_chip = BRIDGE_UNKNOWN;
}

int main(void)
{
    /* The P4 restarted and the LT7911EXS kept running: it gets no reset,
     * at the start or at a later reset of the bridge. */
    power_on(BOARD_LT7911EXS, true);
    tc_hw_reset(&ctx);
    assert(tc_bridge_is_lt7911exs() && resets == 0 && attaches == 1);
    tc_hw_reset(&ctx);
    assert(resets == 0 && attaches == 1 && lt_resets == 2 && input_resets == 0);

    /* A TC358743 gets its reset each time, without the wait for an
     * LT7911EXS, and is not asked for an LT7911EXS again. */
    power_on(BOARD_TC358743, false);
    tc_hw_reset(&ctx);
    assert(!tc_bridge_is_lt7911exs() && resets == 1 && ms_waited < LT_BOOT_MS);
    const unsigned probes = lt_probes;
    tc_hw_reset(&ctx);
    assert(resets == 2 && lt_probes == probes && attaches == 0);

    /* An LT7911EXS that does not answer yet is reset as a TC358743 would
     * be, and is found once its firmware runs. */
    power_on(BOARD_LT7911EXS, false);
    tc_hw_reset(&ctx);
    assert(tc_bridge_is_lt7911exs() && resets == 1 && attaches == 1 && input_resets == 1);

    power_on(BOARD_EMPTY, false);
    tc_hw_reset(&ctx);
    tc_hw_reset(&ctx);
    assert(!tc_bridge_is_lt7911exs() && resets == 2 && attaches == 0);
    board = BOARD_LT7911EXS;
    lt_firmware_runs = true;
    tc_hw_reset(&ctx);
    assert(tc_bridge_is_lt7911exs() && resets == 2 && attaches == 1);

    puts("Bridge selection: running LT7911EXS, TC358743, LT7911EXS after its reset, no answer: PASS");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="video-hdmi-bridge-select-") as directory:
    path = Path(directory)
    (path / "test.c").write_text(preamble + production + checks)
    subprocess.run([
        "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
        "-I", str(components / "jetkvm_hdmi_bridge"),
        str(path / "test.c"), "-o", str(path / "test"),
    ], check=True)
    subprocess.run([str(path / "test")], check=True)
