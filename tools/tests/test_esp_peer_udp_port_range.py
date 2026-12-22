#!/usr/bin/env python3
"""Exercise automatic and bounded local ICE UDP binding without a device."""
from pathlib import Path
import subprocess
import tempfile
import unittest

root = Path(__file__).resolve().parents[2]
source = (root / "third_party/esp_peer/src/transport/udp.c").read_text()
helper = source[source.index("static int bind_udp_port("):
                source.index("void WEAK udp_socket_close(")]
harness = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <netinet/in.h>
#include <sys/socket.h>

static unsigned attempts, requested[8], free_port;
static int error_code;
static bool ipv4_only;
static int fake_bind(int fd, const struct sockaddr *address, socklen_t length) {
    (void)fd; (void)length;
    unsigned port = ntohs(address->sa_family == AF_INET ?
        ((const struct sockaddr_in *)address)->sin_port :
        ((const struct sockaddr_in6 *)address)->sin6_port);
    assert(attempts < 8);
    requested[attempts++] = port;
    if (port == free_port && !(ipv4_only && address->sa_family == AF_INET6)) return 0;
    errno = error_code;
    return -1;
}
typedef struct { uint8_t family; uint16_t port; union { uint8_t ipv4[4]; uint8_t ipv6[16]; }; } esp_peer_addr_t;
typedef struct { int fd, ipv6_fd; esp_peer_addr_t bind_addr; } udp_socket_t;
static uint16_t range_min, range_max;
static int closed_fd;
static bool udp_local_port_range(uint16_t *min, uint16_t *max) {
    *min = range_min; *max = range_max;
    return true;
}
static int fake_close(int fd) { closed_fd = fd; return 0; }
#define WEAK
#define TAG ""
#define ESP_LOGE(tag, message) ((void)0)
#define bind fake_bind
#define close fake_close
HELPER
static void reset(unsigned available, int error) {
    attempts = 0; free_port = available; error_code = error;
}
int main(void) {
    struct sockaddr_in v4 = {.sin_family = AF_INET};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6};
    reset(49153, EADDRINUSE);
    assert(bind_udp_port(1, (struct sockaddr *)&v4, sizeof(v4), &v4.sin_port, 49152, 49154) == 0);
    assert(attempts == 2 && requested[0] == 49152 && requested[1] == 49153);
    reset(49154, EADDRINUSE);
    assert(bind_udp_port(2, (struct sockaddr *)&v6, sizeof(v6), &v6.sin6_port, 49152, 49154) == 0);
    assert(attempts == 3 && requested[2] == 49154);
    v4.sin_port = 0;
    reset(0, EADDRINUSE);
    assert(bind_udp_port(1, (struct sockaddr *)&v4, sizeof(v4), &v4.sin_port, 49152, 49154) == -1);
    assert(attempts == 3 && requested[2] == 49154);
    v4.sin_port = 0;
    reset(0, EACCES);
    assert(bind_udp_port(1, (struct sockaddr *)&v4, sizeof(v4), &v4.sin_port, 49152, 49154) == -1);
    assert(attempts == 1 && errno == EACCES);
    v4.sin_port = v6.sin6_port = 0;
    reset(0, EADDRINUSE);
    assert(bind_udp_port(1, (struct sockaddr *)&v4, sizeof(v4), &v4.sin_port, 0, 0) == 0);
    assert(attempts == 1 && requested[0] == 0);
    assert(bind_udp_port(2, (struct sockaddr *)&v6, sizeof(v6), &v6.sin6_port, 0, 0) == 0);
    assert(attempts == 2 && requested[1] == 0);
    v4.sin_port = htons(60000);
    reset(60000, EADDRINUSE);
    assert(bind_udp_port(1, (struct sockaddr *)&v4, sizeof(v4), &v4.sin_port, 49152, 49154) == -1);
    assert(attempts == 0 && errno == EADDRNOTAVAIL);
    v4.sin_port = htons(49153);
    reset(49153, EADDRINUSE);
    assert(bind_udp_port(1, (struct sockaddr *)&v4, sizeof(v4), &v4.sin_port, 49152, 49154) == 0);
    assert(attempts == 1 && requested[0] == 49153);

    esp_peer_addr_t any = {0};
    udp_socket_t one_port = {.fd = 1, .ipv6_fd = 2};
    range_min = range_max = 49152;
    reset(49152, EADDRINUSE);
    ipv4_only = true;
    assert(udp_socket_bind(&one_port, &any) == 0);
    assert(attempts == 2 && requested[1] == 49152);
    assert(one_port.fd == 1 && one_port.ipv6_fd == -1 && closed_fd == 2);
    reset(0, EADDRINUSE);
    assert(udp_socket_bind(&one_port, &any) == -1);
    puts("local ICE UDP bind range: OK");
}
'''.replace("HELPER", helper)

class LocalUdpPortRangeTest(unittest.TestCase):
    def test_runtime_range(self):
        with tempfile.TemporaryDirectory() as directory:
            c = Path(directory) / "test.c"
            binary = Path(directory) / "test"
            c.write_text(harness)
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            str(c), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
