#!/usr/bin/env python3
"""An offer or a candidate on a signaling socket whose Host the device no
longer takes closes the socket with 4421 and reaches no session.

Upstream signalingStatusUnknownHost: without a password, the Host check
admits the socket once, at the upgrade. A name of a DHCP lease that ended, or
one taken out of the list, must not start a session later. Compiles
close_unknown_host() and receive_signal() of webrtc_websocket.c against
stand-ins.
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
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int esp_err_t;
enum {ESP_OK=0, ESP_ERR_NO_MEM=0x101, ESP_ERR_INVALID_ARG=0x102, ESP_ERR_INVALID_STATE=0x103};
enum {HTTPD_WS_TYPE_CLOSE=8};
enum {WS_CLOSE_UNKNOWN_HOST=8};
enum {JETKVM_CLOUD_SIGNAL_OK=0, JETKVM_CLOUD_SIGNAL_INVALID=1};
enum {WEBRTC_HTTP_CANDIDATE_OK=0};
enum {WEBRTC_SIGNAL_SDP=1, WEBRTC_SIGNAL_CANDIDATE=2};
#define JETKVM_CLOUD_SIGNAL_MAX_SDP_SIZE 64
#define WEBRTC_HTTP_CANDIDATE_REWRITTEN_MAX 64
#define ESP_LOGI(...) ((void)0)
typedef int webrtc_http_candidate_result_t;
typedef struct {uint8_t octet[4];} webrtc_http_ipv4_t;
typedef struct {int unused;} webrtc_http_candidate_policy_t;
typedef struct {struct {const char *data;size_t length;} sdp;} jetkvm_cloud_signal_offer_t;
typedef struct {struct {const char *data;size_t length;} candidate;} jetkvm_cloud_signal_candidate_t;
typedef struct {int type;uint8_t *payload;size_t len;} httpd_ws_frame_t;
typedef struct {int server;} websocket_listener_t;
typedef struct {websocket_listener_t *owner;uint32_t access_epoch;int fd;uint32_t session_id;
    uint32_t generation;webrtc_http_candidate_policy_t candidates;char host[256];} websocket_client_t;

static bool admitted;
static const char *checked_host;
static int close_code, close_reason, closed, sessions, submitted[3], pongs;
static bool jetkvm_access_admits_host(int fd, const char *host) {
 assert(fd==9);checked_host=host;return admitted;
}
static int httpd_ws_send_frame_async(int server,int fd,httpd_ws_frame_t *frame) {
 assert(server==7 && fd==9 && !closed);assert(frame->type==HTTPD_WS_TYPE_CLOSE && frame->len==2);
 close_code=(int)((unsigned)frame->payload[0]<<8|frame->payload[1]);return 0;
}
static void note_close(websocket_client_t *c,int why) {(void)c;close_reason=why;}
static void close_client(websocket_client_t *c) {(void)c;++closed;}
static esp_err_t send_text(websocket_client_t *c,const char *text,size_t size) {
 (void)c;assert(size==4 && !memcmp(text,"pong",4));++pongs;return ESP_OK;
}
static bool starts(const uint8_t *wire,const char *prefix) {return !strncmp((const char *)wire,prefix,strlen(prefix));}
static int jetkvm_cloud_signal_parse_offer(const uint8_t *wire,size_t size,jetkvm_cloud_signal_offer_t *offer) {
 (void)size;if(!starts(wire,"{\"type\":\"offer\""))return JETKVM_CLOUD_SIGNAL_INVALID;
 offer->sdp.data="v=0";offer->sdp.length=3;return JETKVM_CLOUD_SIGNAL_OK;
}
static void jetkvm_cloud_signal_offer_free(jetkvm_cloud_signal_offer_t *offer) {(void)offer;}
static int jetkvm_cloud_signal_parse_candidate(const uint8_t *wire,size_t size,jetkvm_cloud_signal_candidate_t *c) {
 (void)size;if(!starts(wire,"{\"type\":\"new-ice-candidate\""))return JETKVM_CLOUD_SIGNAL_INVALID;
 c->candidate.data="candidate:1";c->candidate.length=11;return JETKVM_CLOUD_SIGNAL_OK;
}
static void jetkvm_cloud_signal_candidate_free(jetkvm_cloud_signal_candidate_t *c) {(void)c;}
static esp_err_t webrtc_transport_websocket_session_create(uint32_t epoch,uint32_t *session,uint32_t *generation) {
 assert(epoch==3);++sessions;*session=5;*generation=2;return ESP_OK;
}
static bool socket_ipv4(int fd,bool peer,webrtc_http_ipv4_t *address) {(void)fd;(void)peer;(void)address;return false;}
static void webrtc_transport_session_set_through_vpn(uint32_t session,bool vpn) {(void)session;(void)vpn;}
static bool jetkvm_access_socket_through_vpn(int fd) {(void)fd;return false;}
static void webrtc_http_candidate_policy_begin(webrtc_http_candidate_policy_t *p,uint32_t session,
    const webrtc_http_ipv4_t *peer,const webrtc_http_ipv4_t *device) {(void)p;(void)session;(void)peer;(void)device;}
static bool webrtc_transport_is_tunnel_address(const uint8_t *address) {(void)address;return false;}
static void webrtc_http_candidate_policy_use_tunnel(webrtc_http_candidate_policy_t *p,const webrtc_http_ipv4_t *d) {(void)p;(void)d;}
static void *jetkvm_memory_policy_control_alloc(size_t size) {return malloc(size);}
static void jetkvm_memory_policy_control_free(void *p) {free(p);}
static void log_sdp_candidates(uint32_t session,const char *sdp,size_t size) {(void)session;(void)sdp;(void)size;}
static void log_candidate(uint32_t session,const char *source,const char *c,size_t size) {(void)session;(void)source;(void)c;(void)size;}
static webrtc_http_candidate_result_t webrtc_http_candidate_policy_rewrite_sdp(webrtc_http_candidate_policy_t *p,
    uint32_t session,const char *sdp,size_t size,char *out,size_t capacity) {
 (void)p;(void)session;assert(size<capacity);memcpy(out,sdp,size);out[size]=0;return WEBRTC_HTTP_CANDIDATE_OK;
}
static webrtc_http_candidate_result_t webrtc_http_candidate_policy_rewrite(webrtc_http_candidate_policy_t *p,
    uint32_t session,const char *c,size_t size,char *out,size_t capacity) {
 (void)p;(void)session;assert(size<capacity);memcpy(out,c,size);out[size]=0;return WEBRTC_HTTP_CANDIDATE_OK;
}
static esp_err_t webrtc_transport_session_submit(uint32_t session,uint32_t generation,int type,const char *data,size_t size) {
 (void)data;(void)size;assert(session==5 && generation==2);++submitted[type];return ESP_OK;
}
static void webrtc_transport_signal_record_drop(void) {}
'''
test = r'''
static const uint8_t offer[] = "{\"type\":\"offer\",\"data\":{}}";
static const uint8_t candidate[] = "{\"type\":\"new-ice-candidate\",\"data\":{}}";
static esp_err_t receive(websocket_client_t *client,const uint8_t *wire) {
 return receive_signal(client,wire,strlen((const char *)wire));
}
int main(void) {
 websocket_listener_t owner={.server=7};
 websocket_client_t client={.owner=&owner,.access_epoch=3,.fd=9,.session_id=5,.generation=2,.host="rack.wl.lan"};
 /* A ping keeps the socket and checks no name. */
 admitted=false;
 assert(receive(&client,(const uint8_t *)"ping")==ESP_OK && pongs==1 && !closed && !checked_host);
 /* While the Host is taken, an offer and a candidate go to the session. */
 admitted=true;
 assert(receive(&client,offer)==ESP_OK && sessions==1 && submitted[WEBRTC_SIGNAL_SDP]==1 && !closed);
 assert(!strcmp(checked_host,"rack.wl.lan"));
 assert(receive(&client,candidate)==ESP_OK && submitted[WEBRTC_SIGNAL_CANDIDATE]==1 && !closed);
 /* Then the name ends: a candidate closes with 4421 and is not submitted. */
 admitted=false;
 assert(receive(&client,candidate)==ESP_OK);
 assert(close_code==4421 && close_reason==WS_CLOSE_UNKNOWN_HOST && closed==1);
 assert(submitted[WEBRTC_SIGNAL_CANDIDATE]==1);
 /* An offer on another such socket starts no session. */
 close_code=0;closed=0;
 assert(receive(&client,offer)==ESP_OK);
 assert(close_code==4421 && closed==1 && sessions==1 && submitted[WEBRTC_SIGNAL_SDP]==1);
 puts("WebSocket close of a Host that is no name of the device: PASS");
}
'''
with tempfile.TemporaryDirectory() as directory:
    p = Path(directory)
    (p / 'test.c').write_text(stub + function(ws, 'static bool close_unknown_host(') +
                              function(ws, 'static esp_err_t receive_signal(') + test)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(p / 'test.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
