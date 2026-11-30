#!/usr/bin/env python3
"""Run the production access point mode against a scripted radio: when the
mode is stored for the next boot, when it ends, and what a radio stop does."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'jetkvm_c5_wifi.c').read_text()
cancel = source[source.index('static void c5_ap_cancel(void)'):
                source.index('/* Keep the mode over a restart, or not. */')]
mode = source[source.index('static c5_conn_state_t c5_conn_access_point(void)'):
              source.index('\nstatic void c5_conn_task(')]
stub = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int esp_err_t;
typedef uint32_t TickType_t;
typedef enum { C5_CONN_SCAN, C5_CONN_CONNECTED, C5_CONN_OFFLINE } c5_conn_state_t;
#define ESP_OK 0
#define C5_NOTIFY_BAND (1U << 6)
#define C5_NOTIFY_CONNECT_NOW (1U << 7)
#define C5_NOTIFY_SETUP_START (1U << 10)
#define C5_NOTIFY_SETUP_STOP (1U << 11)
#define C5_NOTIFY_AP_START (1U << 12)
#define C5_NOTIFY_AP_STOP (1U << 13)
#define C5_NOTIFY_AP_EVENT (1U << 14)
#define C5_CONNECT_ACK_MS 3000U
#define C5_AP_UNJOINED_LIMIT_MS (5U * 60U * 1000U)
#define pdMS_TO_TICKS(x) (x)
#define pdTICKS_TO_MS(x) (x)
#define portENTER_CRITICAL(x) ((void)0)
#define portEXIT_CRITICAL(x) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
static bool s_ap_wanted, s_ap_keep, s_ap_notice, s_ap_active, s_ap_band_auto, s_menu_setup;
static bool s_station_connected;
static uint8_t s_ap_stations, s_ap_channel;
static bool s_ap_joined;
static TickType_t s_ap_ends_at;
static const char *s_ap_error;
static uint32_t s_conn_pending;

/* The test's radio, NVS and clock. */
static TickType_t now;
static int nvs_mode, nvs_writes, radio_starts, radio_stops, start_fails_at, band_applies;
static bool last_from_station, restart_in_pause, off_during_survey;
static esp_err_t c5_apply_band(void) { ++band_applies; return ESP_OK; }
static char calls[128];
static jmp_buf restarted;
static void note(const char *what) { strcat(calls, what); strcat(calls, " "); }
static TickType_t xTaskGetTickCount(void) { return now; }
static void vTaskDelay(TickType_t ticks)
{
    if (ticks == C5_CONNECT_ACK_MS) note("ack");
    /* The pause after a radio stop that the mode did not ask for: a device
     * that restarts never returns from it. */
    if (ticks == 1000U && restart_in_pause) longjmp(restarted, 1);
    now += ticks;
}
static void c5_conn_clear(uint32_t bits) { s_conn_pending &= ~bits; }
static void c5_ap_show(void) {}
static void c5_ap_refuse_commands(void) {}
static void c5_prov_stop(void) { note("prov_stop"); }
static void c5_menu_setup_end(bool joined) { assert(!joined); s_menu_setup = false; note("setup_end"); }
static void c5_conn_disconnect(void) { s_station_connected = false; note("disconnect"); }
static void jetkvm_board_network_set_wifi_joining(const char *ssid) { assert(ssid == NULL); }
static uint8_t c5_ap_survey(void)
{
    note("survey");
    /* The user turns the mode off while the survey scans. */
    if (off_during_survey) s_ap_wanted = false;
    return 6;
}
static esp_err_t c5_ap_radio_start(uint8_t channel, bool from_station)
{
    assert(channel == 6);
    last_from_station = from_station;
    if (++radio_starts == start_fails_at) return 7;
    s_ap_active = true;
    return ESP_OK;
}
static void c5_ap_radio_stop(void) { ++radio_stops; s_ap_active = false; }
static void c5_ap_store(bool on)
{
    if ((nvs_mode == 1) == on) return;
    nvs_mode = on;
    ++nvs_writes;
}

/* What happens while the mode waits. A field that is 0 changes or checks
 * nothing; SET(value) sets or expects the value. Without `bits` the wait
 * times out. */
#define SET(value) ((value) + 1)
typedef struct {
    uint32_t bits;
    TickType_t after;
    int stations, joined, active, wanted, notice, menu;
    uint32_t expect_timeout;
    int expect_stored, expect_end_time;
} step_t;
static const step_t *script;
static unsigned step, steps;
static uint32_t c5_conn_wait(uint32_t wake, uint32_t timeout_ms)
{
    assert(step < steps);
    const step_t *s = &script[step++];
    if (s->expect_timeout) assert(timeout_ms == s->expect_timeout);
    if (s->expect_stored) assert(nvs_mode == s->expect_stored - 1);
    if (s->expect_end_time) assert((s_ap_ends_at != 0U) == (s->expect_end_time - 1));
    if (s->bits == 0U) {
        assert(timeout_ms != UINT32_MAX);
        now += timeout_ms;
        return 0;
    }
    now += s->after;
    /* The event handler counts a device that joins and remembers it. */
    if (s->stations) {
        s_ap_stations = (uint8_t)(s->stations - 1);
        if (s_ap_stations > 0U) s_ap_joined = true;
    }
    if (s->joined) s_ap_joined = s->joined - 1;
    if (s->active) s_ap_active = s->active - 1;
    if (s->wanted) s_ap_wanted = s->wanted - 1;
    if (s->notice) s_ap_notice = s->notice - 1;
    if (s->menu) s_menu_setup = s->menu - 1;
    assert((s->bits & wake) == s->bits);
    s_conn_pending |= s->bits;
    return s->bits;
}
static c5_conn_state_t c5_conn_access_point(void);

static void reset(bool keep)
{
    s_ap_wanted = true;
    s_ap_keep = keep;
    s_ap_notice = s_ap_active = s_ap_band_auto = s_menu_setup = s_station_connected = false;
    s_ap_stations = s_ap_channel = 0;
    s_ap_joined = false;
    s_ap_ends_at = 0;
    s_ap_error = NULL;
    s_conn_pending = 0;
    now = 5000;
    nvs_mode = nvs_writes = radio_starts = radio_stops = start_fails_at = band_applies = 0;
    last_from_station = restart_in_pause = off_during_survey = false;
    calls[0] = '\0';
}
/* True when the mode ended; false when the device restarted in it. */
static bool run(const step_t *list, unsigned count)
{
    script = list;
    steps = count;
    step = 0;
    if (setjmp(restarted)) return false;
    assert(c5_conn_access_point() == C5_CONN_SCAN);
    assert(step == steps);
    return true;
}
#define RUN(list) run(list, sizeof(list) / sizeof(list[0]))
'''
test = r'''
int main(void)
{
    /* From the display: stored at once, no end time, until it is turned off. */
    reset(true);
    const step_t display[] = {
        {.bits = C5_NOTIFY_AP_STOP, .wanted = SET(0), .expect_timeout = UINT32_MAX,
         .expect_stored = SET(1), .expect_end_time = SET(0)},
    };
    assert(RUN(display));
    assert(nvs_mode == 0 && nvs_writes == 2 && radio_starts == 1 && last_from_station);
    assert(radio_stops == 1 && strcmp(calls, "prov_stop disconnect survey ") == 0);

    /* By RPC, from a network: the reply leaves first. Nobody joins, so the
     * mode ends at the limit and was never stored. */
    reset(false);
    s_ap_notice = s_station_connected = true;
    const step_t nobody[] = {
        {.expect_timeout = C5_AP_UNJOINED_LIMIT_MS, .expect_stored = SET(0),
         .expect_end_time = SET(1)},
    };
    assert(RUN(nobody));
    assert(nvs_writes == 0 && !s_ap_wanted && radio_stops == 1 && s_ap_error == NULL);
    assert(now == 5000 + C5_CONNECT_ACK_MS + C5_AP_UNJOINED_LIMIT_MS);
    assert(strcmp(calls, "ack prov_stop disconnect survey ") == 0);

    /* By RPC, and a device joins after a minute: stored from then on, with
     * no end time, also after the device left and the limit passed. An RPC
     * over the access point turns it off: its reply leaves first. */
    reset(false);
    const step_t joined[] = {
        {.bits = C5_NOTIFY_AP_EVENT, .after = 60000, .stations = SET(1),
         .expect_timeout = C5_AP_UNJOINED_LIMIT_MS, .expect_stored = SET(0)},
        {.bits = C5_NOTIFY_AP_EVENT, .after = 1000, .stations = SET(0),
         .expect_timeout = UINT32_MAX, .expect_stored = SET(1), .expect_end_time = SET(0)},
        {.bits = C5_NOTIFY_AP_EVENT, .after = 2U * C5_AP_UNJOINED_LIMIT_MS,
         .expect_timeout = UINT32_MAX, .expect_stored = SET(1)},
        {.bits = C5_NOTIFY_AP_STOP, .wanted = SET(0), .notice = SET(1), .stations = SET(1),
         .expect_timeout = UINT32_MAX, .expect_stored = SET(1)},
    };
    assert(RUN(joined));
    assert(nvs_mode == 0 && radio_stops == 1);
    assert(strcmp(calls, "prov_stop disconnect survey ack ") == 0);

    /* A device joined and left again before the connection task looked: the
     * mode is stored all the same. */
    reset(false);
    const step_t brief[] = {
        {.bits = C5_NOTIFY_AP_EVENT, .after = 1000, .joined = SET(1),
         .expect_timeout = C5_AP_UNJOINED_LIMIT_MS, .expect_stored = SET(0)},
        {.bits = C5_NOTIFY_AP_STOP, .wanted = SET(0), .expect_timeout = UINT32_MAX,
         .expect_stored = SET(1), .expect_end_time = SET(0)},
    };
    assert(RUN(brief));

    /* A device of an earlier mode does not count for the next one. */
    reset(false);
    s_ap_joined = true;
    assert(RUN(nobody));
    assert(nvs_writes == 0);

    /* The mode is turned off while the survey scans: the access point does
     * not start, the station keeps the radio, and only its band returns. */
    reset(true);
    off_during_survey = true;
    assert(run(NULL, 0));
    assert(radio_starts == 0 && radio_stops == 0 && band_applies == 1 && nvs_writes == 0);
    assert(s_ap_error == NULL && !s_ap_active);

    /* A restart stops the radio before the device goes down. The mode that
     * the display stored must still be stored at the next boot. */
    reset(true);
    restart_in_pause = true;
    const step_t radio_stop[] = {
        {.bits = C5_NOTIFY_AP_EVENT, .active = SET(0), .expect_stored = SET(1)},
    };
    assert(!RUN(radio_stop));
    assert(nvs_mode == 1 && radio_starts == 1 && radio_stops == 0);

    /* The radio stops and the device does not restart: the access point
     * starts again, from the stopped radio, and the mode goes on. */
    reset(true);
    const step_t recovered[] = {
        {.bits = C5_NOTIFY_AP_EVENT, .active = SET(0)},
        {.bits = C5_NOTIFY_AP_STOP, .wanted = SET(0), .expect_timeout = UINT32_MAX,
         .expect_stored = SET(1)},
    };
    assert(RUN(recovered));
    assert(radio_starts == 2 && !last_from_station && nvs_mode == 0 && s_ap_error == NULL);

    /* It does not start again: the station takes over for this boot, and the
     * mode stays stored for the next one. */
    reset(true);
    start_fails_at = 2;
    assert(RUN(radio_stop));
    assert(nvs_mode == 1 && !s_ap_wanted && radio_stops == 1);
    assert(strcmp(s_ap_error, "The hotspot stopped") == 0);

    /* A boot with the stored mode whose start fails: the same. */
    reset(true);
    nvs_mode = 1;
    start_fails_at = 1;
    assert(run(NULL, 0));
    assert(nvs_mode == 1 && nvs_writes == 0 && !s_ap_wanted && radio_stops == 1);
    assert(strcmp(s_ap_error, "The hotspot did not start") == 0);

    /* Wi-Fi setup from the menu ends the mode for good, and its start is
     * still pending for the connection task. */
    reset(true);
    const step_t setup[] = {
        {.bits = C5_NOTIFY_SETUP_START, .menu = SET(1), .expect_stored = SET(1)},
    };
    assert(RUN(setup));
    assert(nvs_mode == 0 && !s_ap_wanted && (s_conn_pending & C5_NOTIFY_SETUP_START) != 0U);

    /* The mode starts while setup from the menu runs: setup ends first, and
     * does not start again when the mode ends. */
    reset(true);
    s_menu_setup = true;
    s_conn_pending = C5_NOTIFY_SETUP_START;
    const step_t off[] = {{.bits = C5_NOTIFY_AP_STOP, .wanted = SET(0)}};
    assert(RUN(off));
    assert(strcmp(calls, "prov_stop setup_end disconnect survey ") == 0);
    assert((s_conn_pending & C5_NOTIFY_SETUP_START) == 0U);

    puts("C5 access point mode: stored by the display or the first device, unjoined limit, "
         "radio stop at restart, radio failure, Wi-Fi setup: PASS");
    return 0;
}
'''
# The task loop clears the mode's notifications before it reads the request.
# In the other order a start between the two is lost, and the state that runs
# next waits although the request is set.
loop = source[source.index('static void c5_conn_task('):]
loop = loop[:loop.index('if (access_point) {')]
assert loop.index('c5_conn_clear(C5_NOTIFY_AP_START') < loop.index('const bool access_point = s_ap_wanted;')
assert loop.count('C5_NOTIFY_AP_START') == 1

with tempfile.TemporaryDirectory() as directory:
    p = Path(directory)
    (p / 'test.c').write_text(stub + cancel + mode + test)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(p / 'test.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
