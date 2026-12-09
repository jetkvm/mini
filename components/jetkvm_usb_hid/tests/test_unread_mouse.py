"""Mouse reports for a host that does not read the mouse.

Compiles the production report submission against a model of TinyUSB and of a
host that takes a report at each of its polls, with a clock that only a wait
advances. The checks count the ticks that the caller waited.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


def definition(source, signature):
    start = source.index(signature)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end] + "\n"


def define(source, name):
    return re.search(r"^#define " + name + r" .*$", source, re.M).group(0) + "\n"


MODEL = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_TIMEOUT 0x107
#define ESP_ERR_NOT_FINISHED 0x10c
#define CONFIG_FREERTOS_HZ 100
typedef uint32_t TickType_t;
#define portMAX_DELAY UINT32_MAX
#define pdTRUE 1
#define pdFALSE 0
typedef int portMUX_TYPE;
static portMUX_TYPE s_state_lock;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
typedef enum {
    HID_FUNCTION_KEYBOARD = 0,
    HID_FUNCTION_ABSOLUTE_MOUSE,
    HID_FUNCTION_RELATIVE_MOUSE,
    HID_FUNCTION_WAKE,
    HID_FUNCTION_COUNT,
} hid_function_t;
enum { HID_INSTANCE_CAPACITY = HID_FUNCTION_COUNT };
enum { KEYBOARD = 0, MOUSE = 1 };
static struct { uint8_t function_by_instance[HID_INSTANCE_CAPACITY]; }
    s_descriptor_banks[1] = {{{HID_FUNCTION_KEYBOARD,
                               HID_FUNCTION_ABSOLUTE_MOUSE,
                               HID_FUNCTION_COUNT, HID_FUNCTION_COUNT}}};
static uint8_t s_active_descriptor_bank;
static bool s_descriptor_bank_ready = true;
typedef int SemaphoreHandle_t;
static SemaphoreHandle_t s_report_complete[HID_INSTANCE_CAPACITY] = {0, 1, 2, 3};

/* The host polls every poll_period ticks, 0 for never, and takes the report
 * in flight at a poll. */
static TickType_t now;
static TickType_t poll_period;
static bool in_flight[HID_INSTANCE_CAPACITY];
static TickType_t taken_at[HID_INSTANCE_CAPACITY];
static unsigned sent;

static TickType_t xTaskGetTickCount(void) { return now; }
static bool reports_allowed(void) { return true; }
static void record_report_sent(void) { sent++; }
static bool tud_hid_n_ready(uint8_t instance)
{
    if (in_flight[instance] && poll_period != 0U && now >= taken_at[instance]) {
        in_flight[instance] = false;
    }
    return !in_flight[instance];
}
static bool tud_hid_n_report(uint8_t instance, uint8_t report_id,
                             const void *report, uint16_t size)
{
    (void)report_id;
    (void)report;
    (void)size;
    assert(!in_flight[instance]);
    in_flight[instance] = true;
    if (poll_period != 0U) {
        taken_at[instance] = (now / poll_period + 1U) * poll_period;
    }
    return true;
}
static int xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks)
{
    const uint8_t instance = (uint8_t)semaphore;
    if (in_flight[instance] && poll_period != 0U &&
        taken_at[instance] <= now + ticks) {
        if (taken_at[instance] > now) {
            now = taken_at[instance];
        }
        in_flight[instance] = false;
        return pdTRUE;
    }
    now += ticks;
    return pdFALSE;
}
typedef struct {
    TickType_t started;
    TickType_t budget;
} report_deadline_t;
'''

SCENARIOS = r'''
static TickType_t waited;

static esp_err_t send(uint8_t instance)
{
    const uint8_t report = 0;
    report_deadline_t deadline;
    report_deadline_start(&deadline);
    const TickType_t started = now;
    const esp_err_t error =
        queue_report_locked(instance, 0, &report, sizeof(report), &deadline);
    waited = now - started;
    return error;
}

int main(void)
{
    const TickType_t deadline = milliseconds_to_ticks_ceil(HID_REPORT_DEADLINE_MS);
    const TickType_t unread = milliseconds_to_ticks_ceil(HID_MOUSE_UNREAD_MS);

    /* A host that never reads the mouse: the first report goes in flight,
     * and each next one waits its deadline until the first is old enough. */
    poll_period = 0;
    assert(send(MOUSE) == ESP_OK && waited == 0);
    while (now < unread) {
        assert(send(MOUSE) == ESP_ERR_TIMEOUT && waited == deadline);
    }
    /* From then on a report costs the caller no time. */
    const TickType_t marked = now;
    for (unsigned i = 0; i < 1000; ++i) {
        assert(send(MOUSE) == ESP_ERR_NOT_FINISHED);
    }
    assert(now == marked && sent == 1);

    /* The keyboard of the same host keeps its wait. */
    assert(send(KEYBOARD) == ESP_OK);
    now += unread;
    assert(send(KEYBOARD) == ESP_ERR_TIMEOUT && waited == deadline);
    assert(send(KEYBOARD) == ESP_ERR_TIMEOUT && waited == deadline);

    /* A program opens the mouse: the host takes the old report, and the
     * mouse works as before. */
    poll_period = 1;
    taken_at[MOUSE] = now;
    assert(send(MOUSE) == ESP_OK && waited == 0);
    assert(send(MOUSE) == ESP_OK && waited == 1);
    assert(send(MOUSE) == ESP_OK && waited == 1);

    /* A host whose polls are further apart than the deadline loses reports,
     * but a report is never refused without its wait: a button change keeps
     * its chance. */
    now += 10;
    poll_period = 3;
    unsigned taken = 0;
    for (unsigned i = 0; i < 200; ++i) {
        const esp_err_t error = send(MOUSE);
        assert(error == ESP_OK || (error == ESP_ERR_TIMEOUT && waited == deadline));
        taken += error == ESP_OK;
    }
    assert(taken >= 100);
    return 0;
}
'''


class UnreadMouseTests(unittest.TestCase):
    def test_unread_mouse_reports_cost_no_wait(self):
        source = Path(os.environ.get(
            "USB_HID_SOURCE",
            Path(__file__).parents[1] / "jetkvm_usb_hid.c")).read_text()
        production = (
            define(source, "HID_REPORT_DEADLINE_MS")
            + define(source, "HID_MOUSE_UNREAD_MS")
            + "static TickType_t s_report_in_flight_since[HID_INSTANCE_CAPACITY];\n"
            + "static bool s_mouse_unread[HID_INSTANCE_CAPACITY];\n"
            + "".join(definition(source, signature) for signature in (
                "static TickType_t milliseconds_to_ticks_ceil(",
                "static void report_deadline_start(",
                "static TickType_t report_deadline_remaining(",
                "static bool instance_is_mouse(",
                "static bool submit_report(",
                "static esp_err_t report_timed_out(",
                "static esp_err_t queue_report_locked(",
            )))
        with tempfile.TemporaryDirectory() as temp:
            test_source = Path(temp) / "unread.c"
            test_source.write_text(MODEL + production + SCENARIOS)
            binary = Path(temp) / "unread"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            str(test_source), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True,
                                    text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
