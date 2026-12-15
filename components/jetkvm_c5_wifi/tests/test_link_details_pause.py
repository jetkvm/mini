#!/usr/bin/env python3
from pathlib import Path
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]
source = (component / 'jetkvm_c5_wifi.c').read_text()


def function(signature):
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'


stub = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef int esp_err_t;
#define ESP_OK 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define ESP_LOGI log_off
typedef struct { uint8_t ssid[33]; uint8_t primary; int8_t rssi; } wifi_ap_record_t;
static struct { uint8_t channel; int8_t rssi; char ssid[33]; } s_wifi_settings;
static int s_settings_lock;
static bool s_scan_active, s_station_connected = true, s_link_details_paused;
static int reads, details;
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
static void log_off(const char *tag, const char *format, ...) {(void)tag;(void)format;}
static const char *TAG = "test";
static void jetkvm_board_network_set_wifi_details(const uint8_t *ssid, size_t length, int8_t rssi)
{
    (void)ssid; (void)length; (void)rssi;
    ++details;
}
'''

test = r'''
int main(void)
{
    c5_refresh_link_details();
    assert(reads == 1 && details == 1);
    jetkvm_c5_wifi_pause_link_details(true);
    c5_refresh_link_details();
    c5_refresh_link_details();
    assert(reads == 1 && details == 1);
    jetkvm_c5_wifi_pause_link_details(false);
    c5_refresh_link_details();
    assert(reads == 2 && details == 2);
    return 0;
}
'''

program = (stub
           + function('void jetkvm_c5_wifi_pause_link_details(bool paused)')
           + function('static void c5_refresh_link_details(void)')
           + test)
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / 'test.c').write_text(program)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
