"""Relative movement on the absolute mouse.

Compiles the production absolute and relative mouse report functions against a
model of the report queue, then checks the reports that go to TinyUSB.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


def function(source, name):
    match = re.search(
        r"^(?:static )?esp_err_t " + name + r"\([^;]*?\)\s*\{", source, re.M)
    if not match:
        raise ValueError("Missing production function: " + name)
    depth = 1
    end = match.end()
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


MODEL = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NOT_SUPPORTED 0x106
#define JETKVM_USB_HID_INTERFACE_DISABLED UINT8_MAX
#define JETKVM_USB_HID_ABSOLUTE_MAX 32767
#define ABSOLUTE_MOVE_STEP 32
typedef int portMUX_TYPE;
static portMUX_TYPE s_state_lock;
static int lock_depth;
#define portENTER_CRITICAL(lock) ((void)(lock), ++lock_depth)
#define portEXIT_CRITICAL(lock) ((void)(lock), --lock_depth)
typedef enum {
    HID_FUNCTION_ABSOLUTE_MOUSE,
    HID_FUNCTION_RELATIVE_MOUSE,
} hid_function_t;
enum {
    ABSOLUTE_REPORT_ID_POINTER = 1,
    ABSOLUTE_REPORT_ID_RELATIVE = 3,
};
typedef struct { int unused; } report_deadline_t;
typedef struct __attribute__((packed)) {
    uint8_t buttons;
    uint16_t x;
    uint16_t y;
} absolute_pointer_report_t;
typedef struct __attribute__((packed)) {
    uint8_t buttons;
    int8_t x;
    int8_t y;
} absolute_relative_report_t;
typedef struct __attribute__((packed)) {
    uint8_t buttons;
    int8_t x;
    int8_t y;
    int8_t wheel_y;
    int8_t wheel_x;
} relative_mouse_report_t;
static struct {
    absolute_pointer_report_t absolute_pointer;
    uint8_t absolute_relative_buttons;
    bool absolute_relative_active;
    uint8_t relative_buttons;
} s_ctx;
static int s_report_mutex[2];
static bool absolute_mouse_on = true;
typedef struct {
    uint8_t id;
    uint8_t size;
    uint8_t data[5];
} sent_report_t;
static sent_report_t sent[12];
static unsigned sent_count;
static void xSemaphoreGive(int mutex) { (void)mutex; }
static void record_error(esp_err_t error) { (void)error; }
static int32_t clamp_absolute_coordinate(int32_t coordinate)
{
    return coordinate;
}
static bool active_function_enabled(hid_function_t function)
{
    return function == HID_FUNCTION_ABSOLUTE_MOUSE && absolute_mouse_on;
}
static uint8_t active_instance_for_function(hid_function_t function)
{
    return function == HID_FUNCTION_ABSOLUTE_MOUSE && absolute_mouse_on
        ? 0U : JETKVM_USB_HID_INTERFACE_DISABLED;
}
static esp_err_t lock_instance(uint8_t instance, report_deadline_t *deadline)
{
    (void)instance;
    (void)deadline;
    return ESP_OK;
}
static esp_err_t queue_report_locked(uint8_t instance, uint8_t report_id,
                                     const void *report, uint16_t size,
                                     const report_deadline_t *deadline)
{
    (void)deadline;
    assert(instance == 0U && size <= sizeof(sent[0].data));
    assert(sent_count < sizeof(sent) / sizeof(sent[0]));
    assert(lock_depth == 0);
    sent[sent_count].id = report_id;
    sent[sent_count].size = (uint8_t)size;
    memcpy(sent[sent_count].data, report, size);
    sent_count++;
    return ESP_OK;
}
esp_err_t jetkvm_usb_hid_relative_mouse_report(int8_t dx, int8_t dy,
                                               uint8_t buttons,
                                               int8_t wheel_y,
                                               int8_t wheel_x);
'''

SCENARIOS = r'''
static unsigned checked;

static void expect_pointer(uint8_t buttons, uint16_t x, uint16_t y)
{
    const absolute_pointer_report_t want = {buttons, x, y};
    assert(checked < sent_count);
    assert(sent[checked].id == ABSOLUTE_REPORT_ID_POINTER);
    assert(sent[checked].size == sizeof(want));
    assert(memcmp(sent[checked].data, &want, sizeof(want)) == 0);
    checked++;
}

static void expect_relative(uint8_t buttons, int8_t x, int8_t y)
{
    const absolute_relative_report_t want = {buttons, x, y};
    assert(checked < sent_count);
    assert(sent[checked].id == ABSOLUTE_REPORT_ID_RELATIVE);
    assert(sent[checked].size == sizeof(want));
    assert(memcmp(sent[checked].data, &want, sizeof(want)) == 0);
    checked++;
}

int main(void)
{
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 1) == ESP_OK);
    expect_pointer(1, 100, 200);

    assert(jetkvm_usb_hid_relative_mouse_report(5, -6, 0xe2, 0, 0) == ESP_OK);
    expect_pointer(0, 100, 200);
    expect_relative(2, 5, -6);

    assert(jetkvm_usb_hid_relative_mouse_report(1, 1, 2, 0, 0) == ESP_OK);
    expect_relative(2, 1, 1);

    assert(jetkvm_usb_hid_mouse_move(1, -1) == ESP_OK);
    expect_relative(2, 1, -1);

    assert(jetkvm_usb_hid_absolute_mouse_report(300, 400, 0) == ESP_OK);
    expect_relative(0, 0, 0);
    expect_pointer(0, 300, 400);

    assert(jetkvm_usb_hid_absolute_mouse_report(300, 401, 0) == ESP_OK);
    expect_pointer(0, 300, 401);

    assert(jetkvm_usb_hid_mouse_move(1, 0) == ESP_OK);
    expect_pointer(0, 332, 401);
    assert(checked == sent_count);

    absolute_mouse_on = false;
    assert(jetkvm_usb_hid_relative_mouse_report(1, 1, 0, 0, 0)
           == ESP_ERR_NOT_SUPPORTED);
    assert(checked == sent_count);
    return 0;
}
'''


class AbsoluteRelativeReportTests(unittest.TestCase):
    def test_relative_movement_on_the_absolute_mouse(self):
        source = Path(os.environ.get(
            "USB_HID_SOURCE",
            Path(__file__).parents[1] / "jetkvm_usb_hid.c")).read_text()
        with tempfile.TemporaryDirectory() as temp:
            test_source = Path(temp) / "relative.c"
            test_source.write_text(
                MODEL
                + function(source, "release_absolute_relative_buttons_locked")
                + function(source, "jetkvm_usb_hid_absolute_mouse_report")
                + function(source, "absolute_relative_report")
                + function(source, "jetkvm_usb_hid_mouse_move")
                + function(source, "jetkvm_usb_hid_relative_mouse_report")
                + SCENARIOS)
            binary = Path(temp) / "relative"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            str(test_source), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True,
                                    text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
