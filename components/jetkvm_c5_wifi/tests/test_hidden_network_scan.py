#!/usr/bin/env python3
"""Run the production Wi-Fi scan against scripted access points: which names
the device asks for over the air, which saved networks it then joins, and
when it records a network as hidden."""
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
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wifi_network_list.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_NOT_FINISHED 0x10c
#define portMAX_DELAY 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define ESP_LOGI log_off
#define ESP_LOGW log_off
#define C5_SCAN_RECORDS_MAX 128U
#define C5_HIDDEN_RECORDS_MAX 4U
#define JETKVM_WIFI_MAX_SCAN_RESULTS 2U
typedef enum {
    WIFI_AUTH_OPEN, WIFI_AUTH_WEP, WIFI_AUTH_WPA_PSK, WIFI_AUTH_WPA2_PSK, WIFI_AUTH_WPA_WPA2_PSK,
    WIFI_AUTH_ENTERPRISE, WIFI_AUTH_WPA3_PSK, WIFI_AUTH_WPA2_WPA3_PSK, WIFI_AUTH_OWE,
} wifi_auth_mode_t;
typedef struct { uint8_t bssid[6]; uint8_t ssid[33]; uint8_t primary; int8_t rssi; wifi_auth_mode_t authmode; } wifi_ap_record_t;
typedef struct { uint8_t *ssid; uint8_t *bssid; uint8_t channel; bool show_hidden; } wifi_scan_config_t;
typedef struct { char ssid[33]; int8_t rssi; uint8_t channel; bool secure, saved; } jetkvm_wifi_scan_entry_t;
typedef struct { bool scanning; uint8_t count; jetkvm_wifi_scan_entry_t entries[JETKVM_WIFI_MAX_SCAN_RESULTS]; } jetkvm_wifi_scan_t;
static const char *TAG = "test";
static int s_settings_lock;
static void *s_networks_lock;
static wifi_network_list_t s_networks;
static jetkvm_wifi_scan_t s_scan_cache;
static uint32_t s_scan_named[C5_SCAN_RECORDS_MAX];
static uint16_t s_scan_named_count;
static bool s_scan_active, s_scan_failed, s_station_connected;
static char s_current_ssid[33];
static uint8_t s_conn_hidden_checks;
static bool s_conn_hidden_check_due, s_conn_hidden_missed;
static int xSemaphoreTake(void *l, int t) {(void)l;(void)t;return 1;}
static void xSemaphoreGive(void *l) {(void)l;}
static const char *esp_err_to_name(esp_err_t e) {(void)e;return "error";}
static void log_off(const char *tag, const char *format, ...) {(void)tag;(void)format;}

/* The air: each AP sends its name in beacons unless it is hidden; a hidden
 * AP answers only a probe request that carries its name. */
typedef struct { const char *ssid; bool hidden; int8_t rssi; uint8_t channel; } ap_t;
static const ap_t *air;
static size_t air_count;
static wifi_ap_record_t results[8];
static uint16_t result_count;
/* Every scan the radio made: "*" for one that asked for no name, else the
 * name it sent. */
static char asked[256];
static int saves;
static esp_err_t fail_named_scan;
static bool fail_scan;
static bool stop_for_phone_expected;
static bool drop_link;
static const char *failed_recently;
/* The AP the station is joined to: the last BSSID byte, which is the AP's
 * place in `air` plus one. */
static uint8_t joined_ap;

static esp_err_t c5_scan_start_and_wait(const wifi_scan_config_t *config, bool stop_for_phone)
{
    assert(stop_for_phone == stop_for_phone_expected);
    const char *name = config != NULL && config->ssid != NULL ? (const char *)config->ssid : NULL;
    strcat(asked, name != NULL ? name : "*");
    strcat(asked, " ");
    if (drop_link) s_station_connected = false;
    if (fail_scan) return ESP_FAIL;
    if (name != NULL && fail_named_scan != ESP_OK) return fail_named_scan;
    const bool show_hidden = config != NULL && config->show_hidden;
    result_count = 0;
    for (size_t i = 0; i < air_count; ++i) {
        if (name != NULL && strcmp(air[i].ssid, name) != 0) continue;
        if (name == NULL && air[i].hidden && !show_hidden) continue;
        wifi_ap_record_t *r = &results[result_count++];
        memset(r, 0, sizeof(*r));
        r->bssid[5] = (uint8_t)(i + 1U);
        if (name != NULL || !air[i].hidden) memcpy(r->ssid, air[i].ssid, strlen(air[i].ssid));
        r->primary = air[i].channel;
        r->rssi = air[i].rssi;
        r->authmode = WIFI_AUTH_WPA2_PSK;
    }
    return ESP_OK;
}
static esp_err_t esp_wifi_scan_get_ap_num(uint16_t *n) {*n = result_count;return ESP_OK;}
static esp_err_t esp_wifi_scan_get_ap_records(uint16_t *n, wifi_ap_record_t *out)
{
    if (*n > result_count) *n = result_count;
    memcpy(out, results, *n * sizeof(*out));
    result_count = 0;
    return ESP_OK;
}
static esp_err_t esp_wifi_clear_ap_list(void) {result_count = 0;return ESP_OK;}
static esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap)
{
    if (!s_station_connected) return ESP_FAIL;
    memset(ap, 0, sizeof(*ap));
    ap->bssid[5] = joined_ap;
    return ESP_OK;
}
static bool c5_auth_failed_recently(const uint8_t *ssid, size_t length)
{
    return failed_recently != NULL && strlen(failed_recently) == length &&
           memcmp(failed_recently, ssid, length) == 0;
}
/* What a restart would load: the list as last written. */
static wifi_network_list_t stored;
static esp_err_t save_result;
static esp_err_t c5_save_networks_locked(const wifi_network_list_t *list)
{
    ++saves;
    if (save_result == ESP_OK) stored = *list;
    return save_result;
}

typedef enum { C5_CONN_SCAN, C5_CONN_CONNECTED, C5_CONN_OFFLINE } c5_conn_state_t;
typedef enum { C5_JOIN_OK, C5_JOIN_AUTH, C5_JOIN_NOT_FOUND, C5_JOIN_FAILED } c5_join_result_t;
typedef int wifi_join_failure_t;
#define C5_OFFLINE_RESCAN_MS 30000U
#define C5_NOTIFY_DISCONNECTED (1U << 1)
#define C5_NOTIFY_RESCAN (1U << 2)
#define C5_NOTIFY_SCAN_REQUEST (1U << 3)
#define C5_NOTIFY_COMMANDS (1U << 7)
#define pdMS_TO_TICKS(ms) (ms)
static uint32_t last_wait_ms;
static uint32_t wait_bits;
static uint32_t c5_conn_wait(uint32_t wake, uint32_t timeout_ms)
{
    last_wait_ms = timeout_ms;
    uint32_t bits = wait_bits & wake;
    wait_bits = 0;
    return bits;
}
static void c5_conn_clear(uint32_t bits) {(void)bits;}
static void c5_conn_disconnect(void) {s_station_connected = false;}
static void vTaskDelay(uint32_t ticks) {(void)ticks;}
static c5_join_result_t c5_join(const wifi_saved_network_t *network, uint8_t channel,
                                uint8_t other_band_channel, wifi_join_failure_t *failure)
{
    (void)network;(void)channel;(void)other_band_channel;(void)failure;
    drop_link = false;
    s_station_connected = true;
    return C5_JOIN_OK;
}
static void c5_auth_failure_set(const uint8_t *ssid, size_t length, bool failed)
{
    (void)ssid;(void)length;(void)failed;
}
static int link_reads_asked;
static void c5_refresh_link_details_soon(void) {++link_reads_asked;}
static void c5_legacy_copy_write(const uint8_t *ssid, size_t ssid_len,
                                 const uint8_t *password, size_t password_len)
{
    (void)ssid;(void)ssid_len;(void)password;(void)password_len;
}
'''

test = r'''
#define S(text) (const uint8_t *)(text), strlen(text)

static void save(const char *ssid, bool hidden)
{
    assert(wifi_network_list_upsert(&s_networks, S(ssid), S("password1")) == WIFI_NETWORK_LIST_OK);
    s_networks.items[wifi_network_list_find(&s_networks, S(ssid))].hidden = hidden;
}

static bool hidden(const char *ssid)
{
    return s_networks.items[wifi_network_list_find(&s_networks, S(ssid))].hidden;
}

static size_t scan(const ap_t *aps, size_t count, wifi_network_candidate_t *out,
                   wifi_network_list_t *snapshot)
{
    air = aps;
    air_count = count;
    asked[0] = '\0';
    saves = 0;
    return c5_scan(snapshot, out, NULL, NULL, true);
}

static void reset(void)
{
    wifi_network_list_init(&s_networks);
    s_station_connected = false;
    memset(s_current_ssid, 0, sizeof(s_current_ssid));
    fail_named_scan = ESP_OK;
    fail_scan = false;
    save_result = ESP_OK;
    wifi_network_list_init(&stored);
    stop_for_phone_expected = true;
    failed_recently = NULL;
    drop_link = false;
    joined_ap = 0;
    s_conn_hidden_checks = 0;
    s_conn_hidden_check_due = true;
    wait_bits = 0;
}

int main(void)
{
    const ap_t street[] = {
        {"Neighbour", false, -40, 1},
        {"Attic", true, -55, 44},
    };
    wifi_network_candidate_t out[WIFI_NETWORK_LIST_MAX];
    wifi_network_list_t snapshot;

    /* Offline, the hidden saved network is asked for by name and joined on
     * the channel where it answered. The saved network that is not hidden
     * and not in range is never named over the air. */
    reset();
    save("Away", false);
    save("Attic", true);
    size_t n = scan(street, 2, out, &snapshot);
    assert(link_reads_asked == 1 && !s_scan_active);
    assert(strcmp(asked, "* Attic ") == 0);
    assert(n == 1 && snapshot.items[out[0].index].ssid_len == 5 &&
           memcmp(snapshot.items[out[0].index].ssid, "Attic", 5) == 0);
    assert(out[0].channel == 44 && out[0].rssi == -55);
    /* Not seen by name, and offline: nothing changes, nothing is written. */
    assert(hidden("Attic") && !hidden("Away") && saves == 0);

    /* A saved network that is not marked hidden is not asked for, so a
     * hidden AP of that name stays out of reach. */
    reset();
    save("Attic", false);
    n = scan(street, 2, out, &snapshot);
    assert(strcmp(asked, "* ") == 0 && n == 0);

    /* Joined to it, the scan lists its AP without a name: the network is
     * marked hidden, once, the check after the join ends, and no name is
     * asked for while the device is online. */
    s_station_connected = true;
    strcpy(s_current_ssid, "Attic");
    joined_ap = 2;
    s_conn_hidden_checks = 3;
    n = scan(street, 2, out, &snapshot);
    assert(strcmp(asked, "* ") == 0 && hidden("Attic") && snapshot.items[0].hidden && saves == 1);
    assert(s_conn_hidden_checks == 0);
    (void)scan(street, 2, out, &snapshot);
    assert(saves == 0);

    /* Joined to a network whose AP the scan missed, next to a nameless AP:
     * nothing is recorded, and the check after the join stays open. */
    reset();
    save("Home", false);
    s_station_connected = true;
    strcpy(s_current_ssid, "Home");
    joined_ap = 9;
    s_conn_hidden_checks = 3;
    (void)scan(street, 2, out, &snapshot);
    assert(!hidden("Home") && saves == 0 && s_conn_hidden_checks == 3);

    /* A link that drops during the scan shows nothing about its network. */
    reset();
    save("Attic", false);
    s_station_connected = true;
    strcpy(s_current_ssid, "Attic");
    joined_ap = 2;
    drop_link = true;
    (void)scan(street, 2, out, &snapshot);
    assert(!hidden("Attic") && saves == 0);

    /* Another network out of range while the device is online is not
     * marked: it is not the one the device is joined to. */
    reset();
    save("Away", false);
    save("Home", false);
    s_station_connected = true;
    strcpy(s_current_ssid, "Home");
    joined_ap = 1;
    const ap_t home[] = {{"Home", false, -50, 6}};
    (void)scan(home, 1, out, &snapshot);
    assert(!hidden("Away") && !hidden("Home") && saves == 0);

    /* An AP that sends the name again (the owner turned hiding off) clears
     * the mark, and the network joins from the scan without a question. */
    reset();
    save("Attic", true);
    const ap_t shown[] = {{"Attic", false, -50, 36}};
    n = scan(shown, 1, out, &snapshot);
    assert(strcmp(asked, "* ") == 0 && !hidden("Attic") && saves == 1);
    assert(n == 1 && out[0].channel == 36);

    /* A hidden network whose password failed in the last minutes is not
     * asked for; the other one is. */
    reset();
    save("Attic", true);
    save("Cellar", true);
    failed_recently = "Attic";
    (void)scan(street, 2, out, &snapshot);
    assert(strcmp(asked, "* Cellar ") == 0);

    /* A phone that connects for setup stops the question; the questions for
     * the other hidden networks wait for the next scan. */
    reset();
    save("Attic", true);
    save("Cellar", true);
    fail_named_scan = ESP_ERR_NOT_FINISHED;
    n = scan(street, 2, out, &snapshot);
    assert(strcmp(asked, "* Attic ") == 0 && n == 0);

    /* After a join by name, scans that fail or that the link does not last
     * through spend no check: the next scan that works still marks the
     * network. */
    reset();
    save("Attic", false);
    s_station_connected = true;
    strcpy(s_current_ssid, "Attic");
    joined_ap = 2;
    s_conn_hidden_checks = 3;
    air = street;
    air_count = 2;
    stop_for_phone_expected = false;
    for (int i = 0; i < 3; ++i) {
        drop_link = true;
        assert(c5_conn_connected(&(wifi_saved_network_t){0}) == C5_CONN_CONNECTED);
    }
    fail_scan = true;
    for (int i = 0; i < 3; ++i) assert(c5_conn_connected(&(wifi_saved_network_t){0}) == C5_CONN_CONNECTED);
    fail_scan = false;
    assert(!hidden("Attic") && s_conn_hidden_checks == 3 && last_wait_ms == C5_OFFLINE_RESCAN_MS);
    assert(c5_conn_connected(&(wifi_saved_network_t){0}) == C5_CONN_CONNECTED);
    assert(hidden("Attic") && s_conn_hidden_checks == 0 && last_wait_ms == UINT32_MAX);

    /* A mark whose write failed is written by the next scan, so a restart
     * after that loads the network as hidden. */
    reset();
    save("Attic", false);
    s_station_connected = true;
    strcpy(s_current_ssid, "Attic");
    joined_ap = 2;
    save_result = ESP_FAIL;
    (void)scan(street, 2, out, &snapshot);
    assert(hidden("Attic") && saves == 1 && stored.count == 0);
    save_result = ESP_OK;
    (void)scan(street, 2, out, &snapshot);
    assert(saves == 1 && stored.items[wifi_network_list_find(&stored, S("Attic"))].hidden);
    (void)scan(street, 2, out, &snapshot);
    assert(saves == 0);

    /* A scan the web UI asks for does not spend a check, and the next check
     * waits for the 30-second timeout instead of following at once. */
    reset();
    save("Home", false);
    s_station_connected = true;
    strcpy(s_current_ssid, "Home");
    joined_ap = 9;
    s_conn_hidden_checks = 3;
    air = street;
    air_count = 2;
    stop_for_phone_expected = false;
    asked[0] = '\0';
    wait_bits = C5_NOTIFY_SCAN_REQUEST;
    assert(c5_conn_connected(&(wifi_saved_network_t){0}) == C5_CONN_CONNECTED);
    assert(strcmp(asked, "* * ") == 0 && s_conn_hidden_checks == 2);
    assert(c5_conn_connected(&(wifi_saved_network_t){0}) == C5_CONN_CONNECTED);
    assert(strcmp(asked, "* * ") == 0 && s_conn_hidden_checks == 2 &&
           last_wait_ms == C5_OFFLINE_RESCAN_MS);
    assert(c5_conn_connected(&(wifi_saved_network_t){0}) == C5_CONN_CONNECTED);
    assert(strcmp(asked, "* * * ") == 0 && s_conn_hidden_checks == 1);

    /* Three scans that the link lasted through and that missed the joined
     * AP end the check; no further scan is made. */
    reset();
    save("Home", false);
    s_station_connected = true;
    strcpy(s_current_ssid, "Home");
    joined_ap = 9;
    s_conn_hidden_checks = 3;
    stop_for_phone_expected = false;
    for (int i = 0; i < 3; ++i) assert(c5_conn_connected(&(wifi_saved_network_t){0}) == C5_CONN_CONNECTED);
    assert(s_conn_hidden_checks == 0 && last_wait_ms == UINT32_MAX);
    asked[0] = '\0';
    assert(c5_conn_connected(&(wifi_saved_network_t){0}) == C5_CONN_CONNECTED);
    assert(asked[0] == '\0' && !hidden("Home"));

    /* BLE setup joins a network by name that the last scan did not name, and
     * the link drops before any check scan: the network is stored as hidden,
     * so the offline scan asks for it by name and joins it. A joined network
     * that the last scan named stays unmarked and is never named on the air. */
    reset();
    save("Away", false);
    (void)scan(street, 2, out, &snapshot);
    esp_err_t error = ESP_FAIL;
    assert(c5_store_network(S("Attic"), S("password1"), true, true, &error) == WIFI_NETWORK_LIST_OK &&
           error == ESP_OK);
    assert(c5_store_network(S("Neighbour"), S("password1"), true, true, &error) == WIFI_NETWORK_LIST_OK &&
           error == ESP_OK);
    assert(stored.items[wifi_network_list_find(&stored, S("Attic"))].hidden);
    assert(!stored.items[wifi_network_list_find(&stored, S("Neighbour"))].hidden);
    n = scan(street, 2, out, &snapshot);
    assert(strcmp(asked, "* Attic ") == 0 && n == 2);

    /* The scan cache keeps only the strongest SSIDs; a joined network that
     * the last scan listed below them is not marked. */
    reset();
    save("Away", false);
    const ap_t crowd[] = {
        {"Loud", false, -30, 1},
        {"Neighbour", false, -40, 6},
        {"Faint", false, -85, 11},
    };
    (void)scan(crowd, 3, out, &snapshot);
    assert(c5_store_network(S("Faint"), S("password1"), true, false, &error) == WIFI_NETWORK_LIST_OK &&
           error == ESP_OK);
    assert(!stored.items[wifi_network_list_find(&stored, S("Faint"))].hidden);

    puts("C5 hidden networks: asked by name only when marked and offline, marked when joined "
         "and its AP sends no name, cleared when shown: PASS");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / 'test.c').write_text(
        stub +
        function('static wifi_network_security_t c5_security(wifi_auth_mode_t authmode)') +
        function('static uint32_t c5_ssid_hash(') +
        function('static wifi_network_list_result_t c5_store_network(') +
        function('static void c5_note_scan(') +
        function('static size_t c5_ask_hidden(') +
        function('static size_t c5_scan(') +
        function('static c5_conn_state_t c5_conn_connected(') + test)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-D_DEFAULT_SOURCE', f'-I{component / "include"}', str(path / 'test.c'),
                    str(component / 'wifi_network_list.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
