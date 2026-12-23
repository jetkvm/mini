#!/usr/bin/env python3
from pathlib import Path
import subprocess
import tempfile

COMPONENT = Path(__file__).resolve().parents[1]
OVERRIDE = (COMPONENT / "peer_udp_timeout_override.c").read_text()
UDP = (COMPONENT.parents[1] / "third_party/esp_peer/src/transport/udp.c").read_text()


def function(source, signature):
    start = source.index(signature)
    pos = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[start:pos] + "\n"


PREAMBLE = r"""
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#define WEAK
#define TAG "UDP"
static int errors_logged;
#define ESP_LOGE(...) (++errors_logged)
typedef struct { int family; uint16_t port; union { uint8_t ipv4[4]; uint8_t ipv6[16]; }; } esp_peer_addr_t;
typedef struct { int fd, ipv6_fd; uint32_t sin6_scope_id; atomic_int user_count; } udp_socket_t;
static void udp_add_user(udp_socket_t *s) { atomic_fetch_add(&s->user_count, 1); }
static void udp_dec_user(udp_socket_t *s) { atomic_fetch_sub(&s->user_count, 1); }
static void measure_start(const char *tag) { (void)tag; }
static void measure_stop(const char *tag) { (void)tag; }

/* A 100 Hz tick, and a timer that wakes the task 50 us after its time. */
typedef uint32_t TickType_t;
typedef int esp_err_t;
typedef int *esp_timer_handle_t;
typedef int *SemaphoreHandle_t;
#define ESP_OK 0
#define pdTRUE 1
#define portTICK_PERIOD_MS 10
#define pdMS_TO_TICKS(ms) ((TickType_t)((ms) / 10))
static int timer, wake;
static esp_timer_handle_t s_sleep_timer = &timer;
static SemaphoreHandle_t s_sleep_done = &wake;
static int64_t now_us, timer_end_us;
static int timer_starts, tick_delays, timer_error, timer_late_us;
static esp_err_t esp_timer_start_once(esp_timer_handle_t handle, uint64_t us)
{
    assert(handle == &timer);
    if (timer_error) return timer_error;
    ++timer_starts;
    assert(!wake);
    timer_end_us = now_us + (int64_t)us + 50 + timer_late_us;
    return ESP_OK;
}
static void vTaskDelay(TickType_t ticks)
{
    assert(ticks > 0);
    ++tick_delays;
    now_us = (now_us / 10000 + ticks) * 10000;
}
static int xSemaphoreGive(SemaphoreHandle_t handle) { *handle = 1; return pdTRUE; }
static void sleep_timer_done(void *unused);
static int xSemaphoreTake(SemaphoreHandle_t handle, TickType_t ticks)
{
    const int64_t limit_us = (now_us / 10000 + ticks) * 10000;
    if (ticks && timer_end_us <= limit_us) {
        now_us = timer_end_us;
        sleep_timer_done(NULL);
        assert(*handle);
    } else if (ticks) {
        assert(timer_late_us);
        now_us = limit_us;
    }
    const int taken = *handle;
    *handle = 0;
    return taken;
}

/* The queue has room from room_us on. */
static int64_t room_us;
static int sends, send_error = ENOBUFS, unreachable_from;
static ssize_t test_sendto(int fd, const void *buf, size_t len, int flags,
                           const struct sockaddr *to, socklen_t tolen)
{
    (void)buf; (void)flags;
    assert(fd == 5 && to->sa_family == AF_INET && tolen == sizeof(struct sockaddr_in));
    ++sends;
    if (now_us >= room_us) return (ssize_t)len;
    errno = unreachable_from && sends >= unreachable_from ? EHOSTUNREACH : send_error;
    return -1;
}
#define sendto test_sendto
static int test_select(int count, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv)
{
    (void)r; (void)e; (void)tv;
    return count == 6 && FD_ISSET(5, w);
}
#define select test_select
"""

CHECKS = r"""
static udp_socket_t sockets = {.fd = 5, .ipv6_fd = -1};
static int send_at(int64_t start_us, int64_t full_us)
{
    static const uint8_t packet[1200];
    esp_peer_addr_t to = {.family = AF_INET, .port = 4000};
    now_us = start_us;
    room_us = start_us + full_us;
    sends = timer_starts = tick_delays = errors_logged = 0;
    const int ret = udp_socket_sendto(&sockets, &to, packet, sizeof(packet));
    assert(atomic_load(&sockets.user_count) == 0);
    return ret;
}
int main(void)
{
    assert(send_at(3000, 0) == 1200 && sends == 1 && timer_starts == 0);

    /* One datagram drains: the send goes on after 1 ms, not after 20. */
    assert(send_at(3000, 500) == 1200 && sends == 2 && now_us < 3000 + 1100);

    /* 10 ms without room: 1 + 2 + 4 + 8 ms. */
    assert(send_at(3000, 10000) == 1200 && sends == 5 && now_us < 3000 + 15300);

    /* No room at all: 1 + 2 + 4 + 4 * 8 ms, and the result that asks the
     * caller to try again. */
    assert(send_at(3000, INT64_MAX / 2) == -200 && sends == 8 && errors_logged == 0);
    assert(timer_starts == 7 && tick_delays == 0);
    assert(now_us - 3000 > 39000 && now_us - 3000 < 40000);

    /* lwIP's ENOMEM is a full queue as well. */
    send_error = ENOMEM;
    assert(send_at(3000, 500) == 1200 && sends == 2);
    assert(send_at(3000, INT64_MAX / 2) == -200 && sends == 8 && errors_logged == 0);

    send_error = EHOSTUNREACH;
    assert(send_at(3000, 500) == -1 && sends == 1 && errors_logged == 1 && timer_starts == 0);
    send_error = ENOBUFS;

    for (unreachable_from = 2; unreachable_from <= 8; ++unreachable_from) {
        assert(send_at(3000, INT64_MAX / 2) == -1);
        assert(sends == unreachable_from && errors_logged == 1);
    }
    unreachable_from = 0;

    /* A timer that is too late does not hold the send, and its late end does
     * not cut the next wait. */
    timer_late_us = 30000;
    assert(send_at(3000, 500) == 1200 && now_us == 20000);
    sleep_timer_done(NULL);
    timer_late_us = 0;
    assert(send_at(33000, 500) == 1200 && now_us == 33000 + 1050);

    /* Without the timer, or while another task's wait has it, the waits are
     * whole ticks: each one is a delay, never a loop without one. */
    s_sleep_timer = NULL;
    assert(send_at(3000, 500) == 1200 && tick_delays == 1);
    s_sleep_timer = &timer;
    timer_error = 0x103;
    assert(send_at(3000, INT64_MAX / 2) == -200 && tick_delays == 7 && sends == 8);
    puts("UDP send retry: 1 to 8 ms waits, 39 ms bound, -200 after the last, tick fallback: OK");
}
"""

production = (
    function(OVERRIDE, "static void sleep_timer_done(") +
    function(OVERRIDE, "void esp_peer_udp_retry_sleep(uint32_t ms)") +
    function(UDP, "int WEAK udp_socket_sendto(")
)
with tempfile.TemporaryDirectory(prefix="webrtc-udp-retry-") as directory:
    temp = Path(directory)
    (temp / "test.c").write_text(PREAMBLE + production + CHECKS)
    subprocess.run(["cc", "-std=c11", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined",
                    str(temp / "test.c"), "-o", str(temp / "test")], check=True)
    subprocess.run([str(temp / "test")], check=True)
