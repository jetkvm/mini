#!/usr/bin/env python3
"""Run the production setup events and the connection task's wait on two simulated tasks."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'jetkvm_c5_wifi.c').read_text()


def function(signature):
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'


defines = '\n'.join(line for line in source.splitlines() if line.startswith('#define C5_NOTIFY_') and '(1U <<' in line)
stub = r"""
#define _GNU_SOURCE
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int esp_err_t;
typedef uint32_t TickType_t;
typedef void *TaskHandle_t;
typedef enum { WIFI_NETWORK_LIST_OK, WIFI_NETWORK_LIST_FULL } wifi_network_list_result_t;
typedef enum { NETWORK_PROV_WIFI_CRED_RECV, NETWORK_PROV_WIFI_CRED_SUCCESS } network_prov_cb_event_t;
typedef struct { uint8_t ssid[32]; uint8_t password[64]; } wifi_sta_config_t;
#define ESP_OK 0
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) (ms)
#define WIFI_NETWORK_SSID_MAX 32U
#define eSetBits 0
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
static const char *esp_err_to_name(int error) {(void)error;return "";}
static wifi_sta_config_t s_pending_station_config;
static bool s_pending_station_config_valid;
static uint32_t s_conn_pending;
static int handle;
static TaskHandle_t s_conn_task = &handle;
static uint32_t notified, now;
static enum { EVENT_TASK, CONN_TASK } running;
static int saves;
static char saved_ssid[33], saved_password[65];
static void c5_set_current_ssid(const uint8_t *ssid, size_t length) {(void)ssid;(void)length;}
static void jetkvm_network_settings_set_wifi_network(const char *ssid) {(void)ssid;}
static void xTaskNotify(TaskHandle_t task, uint32_t bits, int action) {(void)task;(void)action;notified |= bits;}
static TickType_t xTaskGetTickCount(void) {return now;}
static int xTaskNotifyWait(uint32_t entry, uint32_t leave, uint32_t *bits, TickType_t ticks)
{
    (void)entry; (void)leave;
    if (notified == 0U) {assert(ticks != portMAX_DELAY); now += ticks; return 0;}
    *bits = notified; notified = 0U; return pdTRUE;
}
static wifi_network_list_result_t c5_store_network(const uint8_t *ssid, size_t ssid_len, const uint8_t *password,
    size_t password_len, bool joined, bool replace_oldest, esp_err_t *error)
{
    assert(running == CONN_TASK);
    assert(joined && replace_oldest);
    snprintf(saved_ssid, sizeof(saved_ssid), "%.*s", (int)ssid_len, (const char *)ssid);
    snprintf(saved_password, sizeof(saved_password), "%.*s", (int)password_len, (const char *)password);
    saves++; *error = ESP_OK; return WIFI_NETWORK_LIST_OK;
}
"""
test = r"""
static void phone_sends(const char *ssid, const char *password)
{
    wifi_sta_config_t config = {0};
    memcpy(config.ssid, ssid, strlen(ssid));
    memcpy(config.password, password, strlen(password));
    running = EVENT_TASK;
    c5_provisioning_app_event_handler(NULL, NETWORK_PROV_WIFI_CRED_RECV, &config);
}
static void station_joins(void)
{
    running = EVENT_TASK;
    c5_provisioning_app_event_handler(NULL, NETWORK_PROV_WIFI_CRED_SUCCESS, NULL);
}
int main(void)
{
    /* The end of setup arrives together with the join: saved before the wait returns. */
    phone_sends("Home", "secret-password");
    station_joins();
    assert(s_pending_station_config_valid);
    c5_conn_notify(C5_NOTIFY_PROV_END);
    running = CONN_TASK;
    assert(c5_conn_wait(C5_NOTIFY_PROV_END, 1000U) == C5_NOTIFY_PROV_END);
    assert(saves == 1 && !strcmp(saved_ssid, "Home") && !strcmp(saved_password, "secret-password"));
    static const wifi_sta_config_t empty;
    assert(!s_pending_station_config_valid && !memcmp(&s_pending_station_config, &empty, sizeof(empty)));
    c5_conn_clear(C5_NOTIFY_PROV_END);
    assert(s_conn_pending == 0U);

    /* Setup has not ended yet: saved at once, and the wait goes on. */
    uint8_t full_ssid[33], full_password[65];
    memset(full_ssid, 's', 32); full_ssid[32] = 0;
    memset(full_password, 'p', 64); full_password[64] = 0;
    phone_sends((const char *)full_ssid, (const char *)full_password);
    station_joins();
    running = CONN_TASK;
    assert(c5_conn_wait(C5_NOTIFY_PROV_END, 1000U) == 0U);
    assert(saves == 2 && !strcmp(saved_ssid, (const char *)full_ssid) &&
           !strcmp(saved_password, (const char *)full_password));

    /* A stop of setup clears its end; the network is saved all the same. */
    phone_sends("Office", "");
    station_joins();
    c5_conn_notify(C5_NOTIFY_PROV_END);
    running = CONN_TASK;
    c5_conn_clear(C5_NOTIFY_PROV_END);
    assert(saves == 3 && !strcmp(saved_ssid, "Office") && s_conn_pending == 0U);

    /* A join that no phone asked for saves nothing. */
    station_joins();
    running = CONN_TASK;
    assert(c5_conn_wait(C5_NOTIFY_PROV_END, 1000U) == 0U && saves == 3);
    puts("Provisioned network saved by the connection task: PASS");
}
"""
code = stub + defines + '\n' + ''.join(function(signature) for signature in (
    'static void c5_conn_notify(uint32_t bits)\n',
    'static void c5_save_provisioned_network(void)\n',
    'static void c5_provisioning_app_event_handler(\n',
    'static void c5_conn_collect(TickType_t ticks)\n',
    'static uint32_t c5_conn_wait(uint32_t wake, uint32_t timeout_ms)\n',
    'static void c5_conn_clear(uint32_t bits)\n',
)) + test
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / 'test.c').write_text(code)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
