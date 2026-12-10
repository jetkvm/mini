#!/usr/bin/env python3
"""A signaling socket whose Host is an IPv4 address of none of the device's
interfaces (a 1:1 NAT or a port forward in front of the device) gets an
answer that also offers that address as a server-reflexive candidate.

Compiles collect_own_addresses(), external_address() and send_event() of
webrtc_websocket.c against stand-ins, with the real http_candidate_policy.c.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]


def function(source, signature):
    a = source.index(signature)
    b = source.index('{', a) + 1
    depth = 1
    while depth:
        depth += (source[b] == '{') - (source[b] == '}')
        b += 1
    return source[a:b]


ws = (root / 'webrtc_websocket.c').read_text()
stub = r'''
#include <assert.h>
#include <arpa/inet.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "http_candidate_policy.h"
typedef int esp_err_t;
enum {ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, ESP_ERR_INVALID_ARG=0x102, ESP_ERR_HTTPD_RESULT_TRUNC=0xb008};
typedef int err_t;
enum {ERR_OK=0, ERR_MEM=-1};
#define WS_MESSAGE_MAX 65536U
#define JETKVM_CLOUD_SIGNAL_MAX_SDP_SIZE 32768U
typedef enum {WEBRTC_SIGNAL_NONE=0, WEBRTC_SIGNAL_SDP, WEBRTC_SIGNAL_CANDIDATE} webrtc_signal_type_t;
typedef struct {webrtc_signal_type_t type;const char *data;size_t size;} webrtc_signal_event_t;
typedef enum {JETKVM_CLOUD_SIGNAL_OK=0} jetkvm_cloud_signal_status_t;
typedef struct {const char *candidate;size_t candidate_length;const char *sdp_mid;size_t sdp_mid_length;int sdp_mline_index;}
    jetkvm_cloud_signal_candidate_view_t;
typedef struct {int fd;uint32_t session_id;webrtc_http_candidate_policy_t candidates;
    bool has_external;webrtc_http_ipv4_t external;} websocket_client_t;
typedef struct {const char *host;} httpd_req_t;

typedef struct {uint32_t addr;} ip4_addr_t;
struct netif {struct netif *next;ip4_addr_t ip_addr;};
static struct netif *netif_list;
#define NETIF_FOREACH(n) for ((n) = netif_list; (n) != NULL; (n) = (n)->next)
#define netif_ip4_addr(n) ((const ip4_addr_t *)&(n)->ip_addr)
#define ip4_addr_isany(a) ((a) == NULL || (a)->addr == 0)
#define ip4_addr_get_u32(a) ((a)->addr)

static bool tcpip_up = true;
static err_t tcpip_callback_wait(void (*fn)(void *), void *context) {
 if (!tcpip_up) return ERR_MEM;
 fn(context);
 return ERR_OK;
}
/* As IDF: a value that does not fit is cut and reported. */
static esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *req, const char *field, char *value, size_t size) {
 assert(!strcmp(field, "Host"));
 snprintf(value, size, "%s", req->host);
 return strlen(req->host) < size ? ESP_OK : ESP_ERR_HTTPD_RESULT_TRUNC;
}

static size_t sdp_capacity_refused;
static void *jetkvm_memory_policy_control_alloc(size_t size) {
 return size == sdp_capacity_refused ? NULL : malloc(size);
}
static void jetkvm_memory_policy_control_free(void *p) {free(p);}
static char encoded[70000];
static jetkvm_cloud_signal_status_t jetkvm_cloud_signal_encode_answer(const char *sdp, size_t length, char *out,
                                                                      size_t capacity, size_t *size) {
 assert(length < capacity);
 memcpy(out, sdp, length);
 *size = length;
 return JETKVM_CLOUD_SIGNAL_OK;
}
static jetkvm_cloud_signal_status_t jetkvm_cloud_signal_encode_candidate(const jetkvm_cloud_signal_candidate_view_t *view,
                                                                         char *out, size_t capacity, size_t *size) {
 assert(view->candidate_length < capacity);
 memcpy(out, view->candidate, view->candidate_length);
 *size = view->candidate_length;
 return JETKVM_CLOUD_SIGNAL_OK;
}
static esp_err_t send_text(websocket_client_t *client, const char *text, size_t size) {
 (void)client;
 memcpy(encoded, text, size);
 encoded[size] = 0;
 return ESP_OK;
}
#define ESP_LOGI(...) ((void)0)
'''
test = r'''
static struct netif ethernet, tunnel, idle;

static uint32_t address(const char *text) {
 return inet_addr(text);
}

static bool external_of(const char *host, webrtc_http_ipv4_t *external) {
 httpd_req_t req = {.host = host};
 return external_address(&req, external);
}

static const char ANSWER[] =
 "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
 "a=candidate:0 1 UDP 2122317567 192.168.1.20 61234 typ host\r\n"
 "a=candidate:1 1 UDP 2122317311 2001:db8::20 61235 typ host\r\n";

static void send_answer(websocket_client_t *client) {
 webrtc_signal_event_t event = {.type = WEBRTC_SIGNAL_SDP, .data = ANSWER, .size = sizeof(ANSWER) - 1};
 encoded[0] = 0;
 assert(send_event(client, &event) == ESP_OK);
}

int main(void) {
 ethernet.ip_addr.addr = address("192.168.1.20");
 tunnel.ip_addr.addr = address("100.90.1.2");
 ethernet.next = &idle;
 idle.next = &tunnel;
 netif_list = &ethernet;

 webrtc_http_ipv4_t external;
 assert(external_of("203.0.113.7:8080", &external));
 assert(external.octet[0] == 203 && external.octet[1] == 0 && external.octet[2] == 113 && external.octet[3] == 7);
 assert(!external_of("192.168.1.20", &external));
 assert(!external_of("100.90.1.2:443", &external));
 assert(!external_of("jetkvm.local", &external));
 assert(!external_of("[2001:db8::7]:8080", &external));
 tcpip_up = false;
 assert(!external_of("203.0.113.7", &external));
 tcpip_up = true;
 static struct netif many[7];
 for (unsigned i = 0; i < 7; ++i) {
  many[i].ip_addr.addr = htonl(0x0a000001u + i);
  many[i].next = i + 1 < 6 ? &many[i + 1] : NULL;
 }
 tunnel.next = &many[0];
 assert(external_of("203.0.113.7", &external));
 many[5].next = &many[6];
 assert(!external_of("203.0.113.7", &external));
 tunnel.next = NULL;
 assert(external_of("203.0.113.7", &external));

 websocket_client_t client = {.fd = 9, .session_id = 5, .has_external = true, .external = external};
 send_answer(&client);
 assert(strstr(encoded,
  "a=candidate:0 1 UDP 2122317567 192.168.1.20 61234 typ host\r\n"
  "a=candidate:x0 1 udp 1693397759 203.0.113.7 61234 typ srflx raddr 192.168.1.20 rport 61234\r\n"
  "a=candidate:1 1 UDP 2122317311 2001:db8::20 61235 typ host\r\n"));
 assert(!strstr(encoded, "2001:db8::20 61235 typ host\r\na=candidate:x"));

 const char trickled[] = "a=candidate:0 1 UDP 2122317567 192.168.1.20 61234 typ host\r\n";
 webrtc_signal_event_t candidate = {.type = WEBRTC_SIGNAL_CANDIDATE, .data = trickled, .size = sizeof(trickled) - 1};
 assert(send_event(&client, &candidate) == ESP_OK);
 assert(!strcmp(encoded, "candidate:0 1 UDP 2122317567 192.168.1.20 61234 typ host"));

 sdp_capacity_refused = JETKVM_CLOUD_SIGNAL_MAX_SDP_SIZE + 1U;
 send_answer(&client);
 assert(!strcmp(encoded, ANSWER));
 sdp_capacity_refused = 0;

 client.has_external = false;
 send_answer(&client);
 assert(!strcmp(encoded, ANSWER));
 puts("Signaling socket with a Host that is no address of the device: answer offers it as srflx: PASS");
}
'''
with tempfile.TemporaryDirectory() as directory:
    p = Path(directory)
    own = ws[ws.index('#define OWN_ADDRESSES_MAX'):ws.index('} own_addresses_t;') + len('} own_addresses_t;')]
    (p / 'test.c').write_text(stub + own +
                              function(ws, 'static void collect_own_addresses(') +
                              function(ws, 'static bool external_address(') +
                              function(ws, 'static esp_err_t send_event(') + test)
    subprocess.run(['cc', '-std=c11', '-D_DEFAULT_SOURCE', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', f'-I{root}', str(p / 'test.c'),
                    str(root / 'http_candidate_policy.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
