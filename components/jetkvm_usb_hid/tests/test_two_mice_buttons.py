"""The buttons of the absolute and the relative mouse.

Compiles the production mouse report functions against a model of the report
queue that can time out, then checks the reports that go to TinyUSB.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


def function(source, name):
    match = re.search(
        r"^(?:static )?\w+ " + name + r"\([^;]*?\)\s*\{", source, re.M)
    if not match:
        raise ValueError("Missing production function: " + name)
    depth = 1
    end = match.end()
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end] + "\n"


PRODUCTION = (
    "encode_pointer",
    "record_absolute_pointer",
    "send_absolute_pointer",
    "record_relative_mouse",
    "send_relative_mouse",
    "release_absolute_buttons",
    "release_relative_buttons",
    "jetkvm_usb_hid_absolute_mouse_report",
    "jetkvm_usb_hid_absolute_wheel_report",
    "jetkvm_usb_hid_wheel_report",
    "jetkvm_usb_hid_mouse_move",
    "jetkvm_usb_hid_relative_mouse_report",
    "jetkvm_usb_hid_release_all",
)

MODEL = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_TIMEOUT 0x107
#define JETKVM_USB_HID_INTERFACE_DISABLED UINT8_MAX
#define JETKVM_USB_HID_ABSOLUTE_MAX 32767
#define JETKVM_USB_HID_KEY_COUNT 6
#define ABSOLUTE_MOVE_STEP 32
#define MOUSE_BUTTON_LEFT 1U
#define MOUSE_BUTTON_RIGHT 2U
typedef enum {
    JETKVM_USB_HID_POINTER_MOUSE,
    JETKVM_USB_HID_POINTER_PEN,
    JETKVM_USB_HID_POINTER_TOUCH,
} jetkvm_usb_hid_pointer_t;
static jetkvm_usb_hid_pointer_t pointer_type;
static jetkvm_usb_hid_pointer_t active_pointer_type(void)
{
    return pointer_type;
}
typedef int portMUX_TYPE;
static portMUX_TYPE s_state_lock;
static int lock_depth;
#define portENTER_CRITICAL(lock) ((void)(lock), ++lock_depth)
#define portEXIT_CRITICAL(lock) ((void)(lock), --lock_depth)
typedef enum {
    HID_FUNCTION_KEYBOARD,
    HID_FUNCTION_ABSOLUTE_MOUSE,
    HID_FUNCTION_RELATIVE_MOUSE,
} hid_function_t;
enum {
    ABSOLUTE_REPORT_ID_POINTER = 1,
    ABSOLUTE_REPORT_ID_WHEEL = 2,
};
enum { ABSOLUTE = 1, RELATIVE = 2 };
typedef struct { int unused; } report_deadline_t;
typedef struct __attribute__((packed)) {
    uint8_t buttons;
    uint16_t x;
    uint16_t y;
} absolute_pointer_report_t;
@POINTER_REPORTS@
typedef struct __attribute__((packed)) {
    int8_t wheel_y;
    int8_t wheel_x;
} absolute_wheel_report_t;
typedef struct __attribute__((packed)) {
    uint8_t buttons;
    int8_t x;
    int8_t y;
    int8_t wheel_y;
    int8_t wheel_x;
} relative_mouse_report_t;
static struct {
    uint8_t keyboard_modifier;
    uint8_t keyboard_keys[JETKVM_USB_HID_KEY_COUNT];
    absolute_pointer_report_t absolute_pointer;
    bool absolute_pressed;
    uint8_t relative_buttons;
    bool relative_pressed;
} s_ctx;
static int s_report_mutex[3];
static bool absolute_on = true;
static bool relative_on = true;
typedef struct {
    uint8_t instance;
    uint8_t id;
    uint8_t size;
    uint8_t data[7];
} sent_report_t;
static sent_report_t sent[32];
static unsigned sent_count;
static unsigned checked;
static esp_err_t results[8];
static unsigned result_count;
static void xSemaphoreGive(int mutex) { (void)mutex; }
static void record_error(esp_err_t error) { (void)error; }
static int32_t clamp_absolute_coordinate(int32_t coordinate)
{
    return coordinate < 0 ? 0 :
           coordinate > JETKVM_USB_HID_ABSOLUTE_MAX ?
               JETKVM_USB_HID_ABSOLUTE_MAX : coordinate;
}
static uint8_t active_instance_for_function(hid_function_t function)
{
    if (function == HID_FUNCTION_ABSOLUTE_MOUSE && absolute_on) {
        return ABSOLUTE;
    }
    if (function == HID_FUNCTION_RELATIVE_MOUSE && relative_on) {
        return RELATIVE;
    }
    return JETKVM_USB_HID_INTERFACE_DISABLED;
}
static bool active_function_enabled(hid_function_t function)
{
    return active_instance_for_function(function) !=
           JETKVM_USB_HID_INTERFACE_DISABLED;
}
static esp_err_t lock_instance(uint8_t instance, report_deadline_t *deadline)
{
    (void)instance;
    (void)deadline;
    return ESP_OK;
}
/* The next results of the queue, in order; then ESP_OK. A report that
 * times out is not sent. */
static void then(esp_err_t result)
{
    assert(result_count < sizeof(results) / sizeof(results[0]));
    results[result_count++] = result;
}
static esp_err_t queue_report_locked(uint8_t instance, uint8_t report_id,
                                     const void *report, uint16_t size,
                                     const report_deadline_t *deadline)
{
    (void)deadline;
    assert(lock_depth == 0);
    esp_err_t result = ESP_OK;
    if (result_count > 0U) {
        result = results[0];
        memmove(results, results + 1, --result_count * sizeof(results[0]));
    }
    if (result != ESP_OK) {
        return result;
    }
    assert(size <= sizeof(sent[0].data));
    assert(sent_count < sizeof(sent) / sizeof(sent[0]));
    sent[sent_count].instance = instance;
    sent[sent_count].id = report_id;
    sent[sent_count].size = (uint8_t)size;
    memcpy(sent[sent_count].data, report, size);
    sent_count++;
    return ESP_OK;
}
static esp_err_t send_report(uint8_t instance, uint8_t report_id,
                             const void *report, uint16_t size)
{
    const report_deadline_t deadline = {0};
    return queue_report_locked(instance, report_id, report, size, &deadline);
}
esp_err_t jetkvm_usb_hid_keyboard_report(
    uint8_t modifier, const uint8_t keycodes[JETKVM_USB_HID_KEY_COUNT])
{
    (void)modifier;
    (void)keycodes;
    assert(!"no key is down");
    return ESP_OK;
}
esp_err_t jetkvm_usb_hid_relative_mouse_report(int8_t dx, int8_t dy,
                                               uint8_t buttons,
                                               int8_t wheel_y,
                                               int8_t wheel_x);
'''

SCENARIOS = r'''
static void expect_absolute(uint8_t buttons, uint16_t x, uint16_t y)
{
    const absolute_pointer_report_t want = {buttons, x, y};
    assert(checked < sent_count);
    assert(sent[checked].instance == ABSOLUTE);
    assert(sent[checked].id == ABSOLUTE_REPORT_ID_POINTER);
    assert(sent[checked].size == sizeof(want));
    assert(memcmp(sent[checked].data, &want, sizeof(want)) == 0);
    checked++;
}

static void expect_relative(uint8_t buttons, int8_t x, int8_t y)
{
    const relative_mouse_report_t want = {buttons, x, y, 0, 0};
    assert(checked < sent_count);
    assert(sent[checked].instance == RELATIVE);
    assert(sent[checked].id == 0U);
    assert(sent[checked].size == sizeof(want));
    assert(memcmp(sent[checked].data, &want, sizeof(want)) == 0);
    checked++;
}

static void expect_nothing_more(void)
{
    assert(checked == sent_count);
    assert(result_count == 0U);
}

static void start(bool absolute, bool relative)
{
    memset(&s_ctx, 0, sizeof(s_ctx));
    s_ctx.absolute_pointer.x = JETKVM_USB_HID_ABSOLUTE_MAX / 2;
    s_ctx.absolute_pointer.y = JETKVM_USB_HID_ABSOLUTE_MAX / 2;
    absolute_on = absolute;
    relative_on = relative;
    pointer_type = JETKVM_USB_HID_POINTER_MOUSE;
    sent_count = checked = result_count = 0U;
}

static void input_on_one_mouse_releases_the_other(void)
{
    start(true, true);
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 1) == ESP_OK);
    expect_absolute(1, 100, 200);

    assert(jetkvm_usb_hid_relative_mouse_report(5, -6, 2, 0, 0) == ESP_OK);
    expect_absolute(0, 100, 200);
    expect_relative(2, 5, -6);

    assert(jetkvm_usb_hid_relative_mouse_report(1, 1, 2, 0, 0) == ESP_OK);
    expect_relative(2, 1, 1);

    assert(jetkvm_usb_hid_absolute_mouse_report(300, 400, 0) == ESP_OK);
    expect_relative(0, 0, 0);
    expect_absolute(0, 300, 400);

    assert(jetkvm_usb_hid_absolute_mouse_report(300, 401, 0) == ESP_OK);
    expect_absolute(0, 300, 401);
    expect_nothing_more();
}

static void a_release_that_timed_out_is_sent_again(void)
{
    start(true, true);
    assert(jetkvm_usb_hid_absolute_mouse_report(10, 20, 1) == ESP_OK);
    expect_absolute(1, 10, 20);

    then(ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_relative_mouse_report(1, 1, 0, 0, 0) == ESP_OK);
    expect_relative(0, 1, 1);

    assert(jetkvm_usb_hid_relative_mouse_report(1, 1, 0, 0, 0) == ESP_OK);
    expect_absolute(0, 10, 20);
    expect_relative(0, 1, 1);

    assert(jetkvm_usb_hid_relative_mouse_report(1, 1, 0, 0, 0) == ESP_OK);
    expect_relative(0, 1, 1);
    expect_nothing_more();

    then(ESP_ERR_INVALID_STATE);
    assert(jetkvm_usb_hid_relative_mouse_report(0, 0, 4, 0, 0) ==
           ESP_ERR_INVALID_STATE);
    assert(jetkvm_usb_hid_release_all() == ESP_OK);
    expect_nothing_more();
}

static void the_jiggler_does_not_press_again_after_a_release_timed_out(void)
{
    start(true, true);
    assert(jetkvm_usb_hid_relative_mouse_report(0, 0, 1, 0, 0) == ESP_OK);
    expect_relative(1, 0, 0);

    then(ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_release_all() == ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_mouse_move(1, -1) == ESP_OK);
    expect_relative(0, 1, -1);
    assert(jetkvm_usb_hid_release_all() == ESP_OK);
    expect_nothing_more();

    assert(jetkvm_usb_hid_relative_mouse_report(0, 0, 1, 0, 0) == ESP_OK);
    expect_relative(1, 0, 0);
    then(ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_release_all() == ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_release_all() == ESP_OK);
    expect_relative(0, 0, 0);

    then(ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_relative_mouse_report(0, 0, 1, 0, 0) ==
           ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_release_all() == ESP_OK);
    expect_nothing_more();

    assert(jetkvm_usb_hid_mouse_move(1, -1) == ESP_OK);
    expect_relative(0, 1, -1);
    assert(jetkvm_usb_hid_release_all() == ESP_OK);
    expect_nothing_more();
}

static void a_release_forgets_a_press_that_timed_out(void)
{
    start(true, false);
    then(ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_absolute_mouse_report(50, 60, 1) == ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_release_all() == ESP_OK);
    expect_nothing_more();

    assert(jetkvm_usb_hid_mouse_move(1, 0) == ESP_OK);
    expect_absolute(0, 82, 60);
    expect_nothing_more();
}

static void the_jiggler_moves_the_relative_mouse_when_it_is_on(void)
{
    start(true, true);
    assert(jetkvm_usb_hid_absolute_mouse_report(1000, 1000, 0) == ESP_OK);
    expect_absolute(0, 1000, 1000);
    assert(jetkvm_usb_hid_mouse_move(2, 3) == ESP_OK);
    expect_relative(0, 2, 3);

    relative_on = false;
    assert(jetkvm_usb_hid_absolute_mouse_report(1000, 1000, 1) == ESP_OK);
    expect_absolute(1, 1000, 1000);
    assert(jetkvm_usb_hid_mouse_move(2, 3) == ESP_OK);
    expect_absolute(1, 1064, 1096);
    assert(jetkvm_usb_hid_mouse_move(-127, -127) == ESP_OK);
    expect_absolute(1, 0, 0);

    absolute_on = false;
    assert(jetkvm_usb_hid_mouse_move(1, 1) == ESP_ERR_NOT_SUPPORTED);
    expect_nothing_more();
}

static void input_for_a_mouse_that_is_off(void)
{
    start(true, false);
    assert(jetkvm_usb_hid_relative_mouse_report(1, 1, 1, 0, 0) == ESP_OK);
    expect_nothing_more();

    start(false, true);
    assert(jetkvm_usb_hid_absolute_mouse_report(1, 1, 1) ==
           ESP_ERR_NOT_SUPPORTED);
    expect_nothing_more();
}

static void the_wheel_goes_to_the_absolute_mouse_when_it_is_on(void)
{
    start(true, true);
    assert(jetkvm_usb_hid_wheel_report(1, -1) == ESP_OK);
    assert(sent_count == 1U && sent[0].instance == ABSOLUTE &&
           sent[0].id == ABSOLUTE_REPORT_ID_WHEEL);
}

static void expect_pen(uint8_t switches, uint16_t x, uint16_t y,
                       uint16_t pressure)
{
    const pen_report_t want = {switches, x, y, pressure};
    assert(checked < sent_count);
    assert(sent[checked].instance == ABSOLUTE);
    assert(sent[checked].id == ABSOLUTE_REPORT_ID_POINTER);
    assert(sent[checked].size == sizeof(want));
    assert(memcmp(sent[checked].data, &want, sizeof(want)) == 0);
    checked++;
}

static void expect_touch(uint8_t tip, uint16_t x, uint16_t y)
{
    const touch_report_t want = {tip, 0, x, y, 1};
    assert(checked < sent_count);
    assert(sent[checked].instance == ABSOLUTE);
    assert(sent[checked].id == ABSOLUTE_REPORT_ID_POINTER);
    assert(sent[checked].size == sizeof(want));
    assert(memcmp(sent[checked].data, &want, sizeof(want)) == 0);
    checked++;
}

static void the_pen_hovers_taps_and_leaves(void)
{
    start(true, true);
    pointer_type = JETKVM_USB_HID_POINTER_PEN;
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 0) == ESP_OK);
    expect_pen(PEN_IN_RANGE, 100, 200, 0);
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 1) == ESP_OK);
    expect_pen(PEN_IN_RANGE | PEN_TIP, 100, 200, PEN_PRESSURE_MAX);
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 2) == ESP_OK);
    expect_pen(PEN_IN_RANGE | PEN_TIP | PEN_BARREL, 100, 200,
               PEN_PRESSURE_MAX);
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 0) == ESP_OK);
    expect_pen(PEN_IN_RANGE, 100, 200, 0);

    assert(jetkvm_usb_hid_release_all() == ESP_OK);
    expect_pen(0, 100, 200, 0);
    assert(jetkvm_usb_hid_release_all() == ESP_OK);
    expect_nothing_more();
}

static void the_touch_screen_reports_contacts_only(void)
{
    start(true, true);
    pointer_type = JETKVM_USB_HID_POINTER_TOUCH;
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 0) == ESP_OK);
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 2) == ESP_OK);
    expect_nothing_more();
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 1) == ESP_OK);
    expect_touch(1, 100, 200);
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 300, 1) == ESP_OK);
    expect_touch(1, 100, 300);
    then(ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 300, 0) ==
           ESP_ERR_TIMEOUT);
    assert(jetkvm_usb_hid_absolute_mouse_report(110, 300, 0) == ESP_OK);
    expect_touch(0, 110, 300);
    assert(jetkvm_usb_hid_absolute_mouse_report(120, 300, 0) == ESP_OK);
    expect_nothing_more();

    assert(jetkvm_usb_hid_absolute_mouse_report(5, 6, 1) == ESP_OK);
    expect_touch(1, 5, 6);
    assert(jetkvm_usb_hid_release_all() == ESP_OK);
    expect_touch(0, 5, 6);
    expect_nothing_more();
}

static void the_wheel_of_a_pen_or_a_touch_screen_is_the_relative_mouse(void)
{
    for (int type = JETKVM_USB_HID_POINTER_PEN;
         type <= JETKVM_USB_HID_POINTER_TOUCH; ++type) {
        start(true, true);
        pointer_type = (jetkvm_usb_hid_pointer_t)type;
        assert(jetkvm_usb_hid_wheel_report(1, 0) == ESP_OK);
        assert(sent_count == 1U && sent[0].instance == RELATIVE);
        assert(jetkvm_usb_hid_absolute_wheel_report(1, 0) ==
               ESP_ERR_NOT_SUPPORTED);
        relative_on = false;
        assert(jetkvm_usb_hid_wheel_report(1, 0) == ESP_OK);
        assert(sent_count == 1U);
    }
}

static void the_wheel_keeps_a_pen_contact(void)
{
    start(true, true);
    pointer_type = JETKVM_USB_HID_POINTER_PEN;
    assert(jetkvm_usb_hid_absolute_mouse_report(100, 200, 1) == ESP_OK);
    expect_pen(PEN_IN_RANGE | PEN_TIP, 100, 200, PEN_PRESSURE_MAX);
    assert(jetkvm_usb_hid_wheel_report(1, 0) == ESP_OK);
    assert(sent_count == 2U && sent[1].instance == RELATIVE);
    assert(s_ctx.absolute_pressed && s_ctx.absolute_pointer.buttons == 1U);
}

int main(void)
{
    the_pen_hovers_taps_and_leaves();
    the_touch_screen_reports_contacts_only();
    the_wheel_of_a_pen_or_a_touch_screen_is_the_relative_mouse();
    the_wheel_keeps_a_pen_contact();
    input_on_one_mouse_releases_the_other();
    a_release_that_timed_out_is_sent_again();
    the_jiggler_does_not_press_again_after_a_release_timed_out();
    a_release_forgets_a_press_that_timed_out();
    the_jiggler_moves_the_relative_mouse_when_it_is_on();
    input_for_a_mouse_that_is_off();
    the_wheel_goes_to_the_absolute_mouse_when_it_is_on();
    return 0;
}
'''


class TwoMiceButtonTests(unittest.TestCase):
    def test_two_mice(self):
        source = Path(os.environ.get(
            "USB_HID_SOURCE",
            Path(__file__).parents[1] / "jetkvm_usb_hid.c")).read_text()
        with tempfile.TemporaryDirectory() as temp:
            test_source = Path(temp) / "mice.c"
            reports = source[source.index("enum {\n    PEN_TIP"):]
            reports = reports[:reports.index("} pointer_wire_report_t;")]
            test_source.write_text(
                MODEL.replace("@POINTER_REPORTS@",
                              reports + "} pointer_wire_report_t;")
                + "".join(function(source, name) for name in PRODUCTION)
                + SCENARIOS)
            binary = Path(temp) / "mice"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all",
                            str(test_source), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True,
                                    text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
