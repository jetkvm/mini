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
typedef enum {
    WIFI_NETWORK_LIST_OK, WIFI_NETWORK_LIST_FULL, WIFI_NETWORK_LIST_NOT_FOUND, WIFI_NETWORK_LIST_LAST_NETWORK
} wifi_network_list_result_t;
typedef struct { char ssid[33]; } wifi_network_list_t;
typedef enum { NETWORK_PROV_WIFI_CRED_RECV, NETWORK_PROV_WIFI_CRED_SUCCESS } network_prov_cb_event_t;
typedef struct { uint8_t ssid[32]; uint8_t password[64]; } wifi_sta_config_t;
#define ESP_OK 0
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) (ms)
#define WIFI_NETWORK_SSID_MAX 32U
#define eSetBits 0
#define portENTER_CRITICAL(lock) ((void)0)
#define portEXIT_CRITICAL(lock) ((void)0)
#define xSemaphoreTake(lock, ticks) ((void)0)
#define xSemaphoreGive(lock) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
static const char *esp_err_to_name(int error) {(void)error;return "";}
static wifi_sta_config_t s_pending_station_config;
static bool s_pending_station_config_valid;
static wifi_sta_config_t s_provisioned_config;
static bool s_provisioned_save_waiting;
static bool s_c5_wifi_ready = true;
static char s_current_ssid[33];
static wifi_network_list_t s_networks;
static uint32_t s_conn_pending;
static int handle;
static TaskHandle_t s_conn_task = &handle;
static uint32_t notified, now;
static enum { EVENT_TASK, CONN_TASK } running;
static int saves;
static char saved_password[65];
static const char *removal_during_save;
static const char *c5_remove_network(const char *ssid, bool keep_last);
static esp_err_t c5_save_networks_locked(const wifi_network_list_t *list) {(void)list; return ESP_OK;}
static wifi_network_list_result_t wifi_network_list_forget(wifi_network_list_t *list, const uint8_t *ssid, size_t length)
{
    if (strlen(list->ssid) != length || memcmp(list->ssid, ssid, length) != 0) return WIFI_NETWORK_LIST_NOT_FOUND;
    memset(list, 0, sizeof(*list));
    return WIFI_NETWORK_LIST_OK;
}
#define wifi_network_list_remove wifi_network_list_forget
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
    char name[33];
    snprintf(name, sizeof(name), "%.*s", (int)ssid_len, (const char *)ssid);
    removal_during_save = c5_remove_network(name, false);
    memcpy(s_networks.ssid, name, sizeof(name));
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
static void setup_reports_failure(void)
{
    running = EVENT_TASK;
    s_pending_station_config_valid = false;
}
static uint32_t connection_task_waits(void)
{
    running = CONN_TASK;
    return c5_conn_wait(C5_NOTIFY_PROV_END, 1000U);
}
static bool saved(const char *ssid, const char *password)
{
    return !strcmp(s_networks.ssid, ssid) && !strcmp(saved_password, password);
}
static void saves_before_the_wait_reports_the_end_of_setup(void)
{
    static const wifi_sta_config_t empty;
    phone_sends("Home", "secret-password");
    station_joins();
    c5_conn_notify(C5_NOTIFY_PROV_END);
    assert(connection_task_waits() == C5_NOTIFY_PROV_END);
    assert(saves == 1 && saved("Home", "secret-password"));
    assert(!memcmp(&s_pending_station_config, &empty, sizeof(empty)));
    assert(!memcmp(&s_provisioned_config, &empty, sizeof(empty)));
    c5_conn_clear(C5_NOTIFY_PROV_END);
    assert(s_conn_pending == 0U);
}
static void saves_the_longest_credentials_while_setup_goes_on(void)
{
    char ssid[33], password[65];
    memset(ssid, 's', 32); ssid[32] = 0;
    memset(password, 'p', 64); password[64] = 0;
    phone_sends(ssid, password);
    station_joins();
    assert(connection_task_waits() == 0U);
    assert(saves == 2 && saved(ssid, password));
}
static void saves_when_the_end_of_setup_is_cleared(void)
{
    phone_sends("Office", "");
    station_joins();
    c5_conn_notify(C5_NOTIFY_PROV_END);
    running = CONN_TASK;
    c5_conn_clear(C5_NOTIFY_PROV_END);
    assert(saves == 3 && saved("Office", "") && s_conn_pending == 0U);
}
static void ignores_a_join_without_credentials(void)
{
    station_joins();
    assert(connection_task_waits() == 0U && saves == 3);
}
static void saves_the_joined_network_after_a_disconnect_and_new_credentials(void)
{
    phone_sends("Garage", "joined-password");
    station_joins();
    setup_reports_failure();
    phone_sends("Cellar", "untested-password");
    assert(connection_task_waits() == 0U);
    assert(saves == 4 && saved("Garage", "joined-password"));
    assert(s_pending_station_config_valid && !strcmp((const char *)s_pending_station_config.ssid, "Cellar"));
}
static void refuses_a_removal_until_the_save_has_ended(void)
{
    phone_sends("Garage", "new-password");
    station_joins();
    assert(c5_remove_network("Garage", false) != NULL);
    removal_during_save = NULL;
    assert(connection_task_waits() == 0U);
    assert(removal_during_save != NULL);
    assert(saves == 5 && saved("Garage", "new-password"));
    assert(c5_remove_network("Garage", false) == NULL);
    assert(connection_task_waits() == 0U);
    assert(saves == 5 && s_networks.ssid[0] == 0);
}
int main(void)
{
    saves_before_the_wait_reports_the_end_of_setup();
    saves_the_longest_credentials_while_setup_goes_on();
    saves_when_the_end_of_setup_is_cleared();
    ignores_a_join_without_credentials();
    saves_the_joined_network_after_a_disconnect_and_new_credentials();
    refuses_a_removal_until_the_save_has_ended();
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
    'static const char *c5_remove_network(const char *ssid, bool keep_last)\n{',
)) + test
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / 'test.c').write_text(code)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
