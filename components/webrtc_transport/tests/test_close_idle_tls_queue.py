#!/usr/bin/env python3
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / "components/webrtc_transport/webrtc_http.c").read_text()
close = source[source.index("static void close_idle_tls(void *ticket)"):
               source.index("static void (*s_https_listener)(uint16_t port);")]
harness = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
typedef int esp_err_t;
typedef void *httpd_handle_t;
typedef void *SemaphoreHandle_t;
typedef uint32_t TickType_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms) / 10U)
static int lock_token, closed_token, caller_token;
static SemaphoreHandle_t s_server_lock = &lock_token, s_idle_closed = &closed_token, s_idle_caller = &caller_token;
static uint32_t s_idle_queued;
static atomic_uint_fast32_t s_idle_done;
static void *s_server = (void *)1;
static TickType_t now, closed_wait;
static unsigned refusals, attempts, closes, gives, closed_waits;
static bool lock_held, caller_held, busy;
static void (*queue[4])(void *);
static void *queue_arguments[4];
static unsigned queued_works;
static void run_next_work(void) {
    void (*work)(void *) = queue[0];
    void *argument = queue_arguments[0];
    --queued_works;
    for (unsigned i = 0; i < queued_works; ++i) {
        queue[i] = queue[i + 1]; queue_arguments[i] = queue_arguments[i + 1];
    }
    work(argument);
}
static bool tls_session(httpd_handle_t server, int fd) { (void)server; (void)fd; return true; }
static size_t httpd_sess_close_idle(httpd_handle_t server, bool (*choose)(httpd_handle_t, int)) {
    assert(server == s_server && choose == tls_session); ++closes; return 0;
}
static int xSemaphoreGive(SemaphoreHandle_t semaphore) {
    if (semaphore == s_idle_closed) ++gives;
    return pdTRUE;
}
static int xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks) {
    if (semaphore == s_server_lock) {
        if (!lock_held) return pdTRUE;
        now += ticks; return pdFALSE;
    }
    if (semaphore == s_idle_caller) {
        if (!caller_held) return pdTRUE;
        now += ticks; return pdFALSE;
    }
    if (!busy && gives == 0 && queued_works) { now += 5; run_next_work(); }
    ++closed_waits; closed_wait = ticks;
    if (gives == 0) { now += ticks; return pdFALSE; }
    --gives; return pdTRUE;
}
static TickType_t xTaskGetTickCount(void) { return now; }
static void vTaskDelay(TickType_t ticks) { now += ticks; }
static esp_err_t httpd_queue_work(httpd_handle_t server, void (*work)(void *), void *argument) {
    assert(server == s_server);
    ++attempts;
    if (refusals) { --refusals; return ESP_FAIL; }
    assert(queued_works < 4);
    queue[queued_works] = work; queue_arguments[queued_works++] = argument;
    return ESP_OK;
}
CLOSE
static void reset(unsigned refused) {
    now = 1000; closed_wait = 0; refusals = refused; attempts = closes = gives = closed_waits = 0;
}
int main(void) {
    reset(0); webrtc_transport_http_close_idle_tls(1000);
    assert(attempts == 1 && closes == 1 && closed_waits == 1 && closed_wait == 100 && now == 1005);
    reset(3); webrtc_transport_http_close_idle_tls(1000);
    assert(attempts == 4 && closes == 1 && closed_waits == 1 && closed_wait == 97 && now == 1008);
    reset(1000000); webrtc_transport_http_close_idle_tls(1000);
    assert(attempts == 100 && closes == 0 && closed_waits == 0 && now == 1100);
    reset(0); lock_held = true; webrtc_transport_http_close_idle_tls(1000);
    assert(attempts == 0 && closes == 0 && closed_waits == 0 && now == 1100);
    lock_held = false;
    reset(0); caller_held = true; webrtc_transport_http_close_idle_tls(1000);
    assert(attempts == 0 && closes == 0 && closed_waits == 0 && now == 1100);
    caller_held = false;
    reset(0); busy = true; webrtc_transport_http_close_idle_tls(250);
    assert(attempts == 1 && closes == 0 && now == 1025 && queued_works == 1);
    busy = false; now = 1000; webrtc_transport_http_close_idle_tls(1000);
    assert(closes == 2 && queued_works == 0 && now == 1010);
    reset(0); s_server = NULL; webrtc_transport_http_close_idle_tls(1000);
    assert(attempts == 0 && closes == 0 && closed_waits == 0 && now == 1000);
    puts("close of the kept TLS connections: queued again after a refusal, all of it within its time, and each caller waits for its own: OK");
}
""".replace("CLOSE", close)
with tempfile.TemporaryDirectory() as directory:
    c = Path(directory) / "close_idle_tls.c"
    binary = Path(directory) / "close_idle_tls"
    c.write_text(harness)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", str(c), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
