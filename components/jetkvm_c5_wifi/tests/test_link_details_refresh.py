#!/usr/bin/env python3
from pathlib import Path
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]
source = (component / 'jetkvm_c5_wifi.c').read_text()


def function(signature):
    start = source.index(signature + '\n{')
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'


def define(name):
    line = next(line for line in source.splitlines() if line.startswith(f'#define {name} '))
    return line + '\n'


stub = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef int esp_err_t;
typedef int BaseType_t;
typedef uint32_t TickType_t;
typedef void *TaskHandle_t;
#define ESP_OK 0
#define pdPASS 1
#define pdTRUE 1
#define tskIDLE_PRIORITY 0
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define C5_STATUS_TASK_STACK_BYTES 4096
#define C5_STATUS_TASK_CORE 0
#define pdMS_TO_TICKS(ms) ((TickType_t)((ms) / 10U))
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define ESP_LOGI log_off
#define ESP_LOGW log_off
typedef struct { uint8_t ssid[33]; uint8_t primary; int8_t rssi; } wifi_ap_record_t;
static struct { uint8_t channel; int8_t rssi; char ssid[33]; } s_wifi_settings;
static const char *TAG = "test";
static int s_settings_lock;
static bool s_scan_active, s_station_connected = true, s_link_details_paused;
static TaskHandle_t s_status_task;
static int task_object;
static int reads, details, wakes, creations, waits;
static TickType_t last_timeout;
static uint32_t last_clear;
static int waits_before_stop;
static jmp_buf stop;
static void log_off(const char *tag, const char *format, ...) {(void)tag;(void)format;}
static esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap)
{
    ++reads;
    memset(ap, 0, sizeof(*ap));
    ap->primary = 36;
    ap->rssi = -50;
    return ESP_OK;
}
static esp_err_t esp_wifi_get_max_tx_power(int8_t *power) {*power = 0;return ESP_OK;}
static const char *esp_err_to_name(esp_err_t e) {(void)e;return "ok";}
static void jetkvm_board_network_set_wifi_details(const uint8_t *ssid, size_t length, int8_t rssi)
{
    (void)ssid; (void)length; (void)rssi;
    ++details;
}
static void xTaskNotifyGive(TaskHandle_t task)
{
    assert(task == &task_object);
    ++wakes;
}
static uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t timeout)
{
    last_clear = (uint32_t)clear;
    last_timeout = timeout;
    if (++waits == waits_before_stop) longjmp(stop, 1);
    return 1;
}
static BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*code)(void *), const char *name,
                                                  uint32_t stack, void *argument,
                                                  uint32_t priority, TaskHandle_t *handle,
                                                  int core, uint32_t caps)
{
    (void)code; (void)name; (void)stack; (void)argument;
    (void)priority; (void)core; (void)caps;
    ++creations;
    *handle = &task_object;
    return pdPASS;
}
static void c5_refresh_link_details_soon(void);
'''

test = r'''
int main(void)
{
    jetkvm_c5_wifi_pause_link_details(false);
    assert(wakes == 0);

    c5_start_or_wake_status_task();
    assert(creations == 1 && wakes == 0);
    c5_start_or_wake_status_task();
    assert(creations == 1 && wakes == 1);

    c5_refresh_link_details();
    assert(reads == 1 && details == 1);
    jetkvm_c5_wifi_pause_link_details(true);
    assert(wakes == 1);
    c5_refresh_link_details();
    c5_refresh_link_details();
    assert(reads == 1 && details == 1);
    jetkvm_c5_wifi_pause_link_details(false);
    assert(wakes == 2);
    c5_refresh_link_details();
    assert(reads == 2 && details == 2);

    reads = 0;
    waits_before_stop = 3;
    if (setjmp(stop) == 0) c5_status_task(NULL);
    assert(waits == 3 && reads == 3);
    assert(last_clear == pdTRUE);
    assert(last_timeout == pdMS_TO_TICKS(10000U));
    return 0;
}
'''

program = (stub
           + define('C5_STATUS_UPDATE_MS')
           + function('static void c5_refresh_link_details_soon(void)')
           + function('void jetkvm_c5_wifi_pause_link_details(bool paused)')
           + function('static void c5_refresh_link_details(void)')
           + function('static void c5_status_task(void *argument)')
           + function('static void c5_start_or_wake_status_task(void)')
           + test)
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / 'test.c').write_text(program)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
