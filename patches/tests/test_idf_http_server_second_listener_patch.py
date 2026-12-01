#!/usr/bin/env python3
"""One HTTP server task must serve the HTTP port and the HTTPS port.

Part 1 runs the real server loop, accept function and session setup of
httpd_main.c and httpd_sess.c on loopback sockets, with a main listener and
the second listener of httpd_set_extra_listener():
  - a connection gets the open function of the listener that accepted it;
  - closing the second listener closes its sessions and no other, and leaves
    a session that an asynchronous handler owns;
  - a listener that a control message replaced is not accepted on in the same
    pass. Its descriptor number is the same as the old one, which the
    select() result still names, and accept() would block the server task.

Part 2 runs the real session, handshake and certificate lifetime code of
https_server.c against a model of the server's sessions, on blocking
sockets and with the address sanitizer:
  - a connection is a session before its handshake, and the handshake reads
    only the bytes that have arrived. The server task also serves the HTTP
    port: a client of the HTTPS port that sends nothing must not hold it;
  - a handshake that fails or loses its client closes its session;
  - a connection whose TLS session cannot be made is a session that ends at
    its first bytes, so that the server closes its socket once;
  - a session has the configuration's order of key-exchange groups before
    its handshake starts;
  - a certificate context that was stopped or replaced stays until its last
    session has closed, and is freed exactly once. Every block is freed,
    the session ticket context too, which the SDK's own call leaves.

Part 3 runs the real httpd_sess_process() of httpd_sess.c: the bytes of a
session that is not open yet go to its step function and not to the request
parser, and the first bytes after the step that opens it are a request.

Part 4 runs the real create_secure_context() of https_server.c: when the copy
of the certificate or of the key cannot be made, the session tickets that it
made before are freed too.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SDK = Path(os.environ.get('IDF_PATH', Path.home() / '.espressif/v6.0.2/esp-idf'))
MAIN = 'components/esp_http_server/src/httpd_main.c'
SESS = 'components/esp_http_server/src/httpd_sess.c'
HTTPS = 'components/esp_https_server/src/https_server.c'
PATCH = 'patches/esp-idf-6.0.2-http-server-second-listener.patch'
ORDER = re.findall(r'apply_idf_patch\((patches/esp-idf-6\.0\.2-http-server-[\w-]+\.patch)\)',
                   (ROOT / 'CMakeLists.txt').read_text())
assert PATCH in ORDER, ORDER


def function(text, signature):
    a = text.index(signature)
    b = text.index('{', a)
    end = b + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[a:end]


def block(text, first, last):
    a = text.index(first)
    return text[a:text.index(last, a) + len(last)]


COMMON = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_LOGD(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGE(tag, ...) ((void)(tag))
#define LOG_FMT(x) x
static const char *TAG = "t";
typedef void *httpd_handle_t;
typedef esp_err_t (*httpd_open_func_t)(httpd_handle_t hd, int sockfd);
'''

LOOP_HARNESS = COMMON + r'''
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define DEFAULT_KEEP_ALIVE_IDLE 5
#define DEFAULT_KEEP_ALIVE_INTERVAL 5
#define DEFAULT_KEEP_ALIVE_COUNT 3
typedef uint32_t TickType_t;
typedef int (*httpd_send_func_t)(httpd_handle_t hd, int sockfd, const char *buf, size_t len, int flags);
typedef int (*httpd_recv_func_t)(httpd_handle_t hd, int sockfd, char *buf, size_t len, int flags);
typedef struct {
    uint16_t server_port, backlog_conn, max_open_sockets, recv_wait_timeout, send_wait_timeout;
    bool lru_purge_enable, keep_alive_enable;
    int keep_alive_idle, keep_alive_interval, keep_alive_count;
    httpd_open_func_t open_fn;
} httpd_config_t;
struct sock_db {
    int fd;
    httpd_handle_t handle;
    httpd_send_func_t send_fn;
    httpd_recv_func_t recv_fn;
    uint64_t lru_counter;
    TickType_t accept_tick;
    bool extra, for_async_req;
};
enum { THREAD_RUNNING, THREAD_STOPPING };
enum { HTTP_SERVER_EVENT_ON_CONNECTED = 1 };
struct httpd_data {
    httpd_config_t config;
    int listen_fd, extra_listen_fd, ctrl_fd;
    httpd_open_func_t extra_open_fn;
    bool accepting_extra, extra_listen_changed;
    struct { int status; } hd_td;
    struct sock_db *hd_sd;
    int hd_sd_active_count;
    uint64_t lru_counter;
    int http_server_state;
};
#define SLOTS 6
static struct sock_db sessions[SLOTS];
static struct sock_db *slot(int fd)
{
    for (int i = 0; i < SLOTS; i++) if (sessions[i].fd == fd) return &sessions[i];
    return NULL;
}
static bool httpd_is_sess_available(struct httpd_data *hd) { (void)hd; return slot(-1) != NULL; }
static bool httpd_sess_lru_available(struct httpd_data *hd) { (void)hd; return true; }
/* The sessions of this test send no request: only the listeners are read. */
static void httpd_sess_set_descriptors(struct httpd_data *hd, fd_set *set, int *maxfd)
{
    (void)hd; (void)set; *maxfd = -1;
}
static void httpd_sess_delete_invalid(struct httpd_data *hd) { (void)hd; assert(!"select() failed"); }
typedef struct { fd_set *fdset; struct httpd_data *hd; } process_session_context_t;
static int httpd_process_session(struct sock_db *session, void *context) { (void)session; (void)context; return 1; }
static void httpd_sess_enum(struct httpd_data *hd, int (*each)(struct sock_db *, void *), void *context)
{
    (void)hd; (void)each; (void)context;
}
static struct sock_db *httpd_sess_get(struct httpd_data *hd, int fd) { (void)hd; return slot(fd); }
static struct sock_db *httpd_sess_get_free(struct httpd_data *hd) { (void)hd; return slot(-1); }
static void httpd_sess_delete(struct httpd_data *hd, struct sock_db *session)
{
    close(session->fd);
    session->fd = -1;
    hd->hd_sd_active_count--;
}
static esp_err_t httpd_sess_close_lru_direct(struct httpd_data *hd) { (void)hd; assert(!"no purge here"); return ESP_FAIL; }
static int httpd_default_send(httpd_handle_t hd, int fd, const char *buf, size_t len, int flags)
{
    (void)hd; (void)fd; (void)buf; (void)len; (void)flags; return -1;
}
static int httpd_default_recv(httpd_handle_t hd, int fd, char *buf, size_t len, int flags)
{
    (void)hd; (void)fd; (void)buf; (void)len; (void)flags; return -1;
}
static TickType_t xTaskGetTickCount(void) { return 0; }
static void esp_http_server_dispatch_event(int id, void *data, size_t size) { (void)id; (void)data; (void)size; }
/* The control message of the pass: one function, run in the server loop. */
static void (*s_work)(struct httpd_data *hd);
static void httpd_process_ctrl_msg(struct httpd_data *hd)
{
    char byte;
    assert(read(hd->ctrl_fd, &byte, 1) == 1);
    s_work(hd);
}
static esp_err_t httpd_sess_new(struct httpd_data *hd, int newfd);
@LISTEN_SOCKET@
@SET_EXTRA_LISTENER@
@SESS_NEW@
@ACCEPT_CONN@
@SERVER@

static int plain_fd = -1, tls_fd = -1;
static unsigned plain_calls, tls_calls;
static esp_err_t plain_opened(httpd_handle_t hd, int fd) { (void)hd; plain_fd = fd; plain_calls++; return ESP_OK; }
static esp_err_t tls_opened(httpd_handle_t hd, int fd) { (void)hd; tls_fd = fd; tls_calls++; return ESP_OK; }
static struct sockaddr_in loopback(uint16_t port)
{
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(port)};
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return address;
}
static uint16_t free_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address = loopback(0);
    socklen_t size = sizeof(address);
    assert(fd >= 0 && bind(fd, (struct sockaddr *)&address, sizeof(address)) == 0);
    assert(getsockname(fd, (struct sockaddr *)&address, &size) == 0);
    close(fd);
    return ntohs(address.sin_port);
}
/* The kernel completes the connection in the listener's backlog. */
static int connect_to(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address = loopback(port);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}
static uint16_t s_other_port;
static void close_extra(struct httpd_data *hd) { assert(httpd_set_extra_listener(hd, 0, NULL) == ESP_OK); }
static void replace_extra(struct httpd_data *hd)
{
    assert(httpd_set_extra_listener(hd, s_other_port, tls_opened) == ESP_OK);
}
static void blocked(int signal)
{
    (void)signal;
    static const char text[] = "the server loop blocked\n";
    (void)!write(2, text, sizeof(text) - 1);
    _exit(4);
}
int main(void)
{
    signal(SIGALRM, blocked);
    alarm(10);
    for (int i = 0; i < SLOTS; i++) sessions[i].fd = -1;
    int ctrl[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, ctrl) == 0);
    struct httpd_data hd = {
        .config = {.backlog_conn = 5, .max_open_sockets = SLOTS, .recv_wait_timeout = 5,
                   .send_wait_timeout = 5, .open_fn = plain_opened},
        .extra_listen_fd = -1, .ctrl_fd = ctrl[0], .hd_sd = sessions,
    };
    uint16_t port = free_port(), tls_port = free_port();
    s_other_port = free_port();
    hd.listen_fd = httpd_listen_socket(port, 5);
    assert(hd.listen_fd >= 0);
    assert(httpd_set_extra_listener(&hd, tls_port, tls_opened) == ESP_OK);

    /* A connection on each port, both accepted in one pass. */
    int plain_client = connect_to(port), tls_client = connect_to(tls_port);
    assert(plain_client >= 0 && tls_client >= 0);
    assert(httpd_server(&hd) == ESP_OK);
    assert(plain_calls == 1 && tls_calls == 1 && hd.hd_sd_active_count == 2);
    struct sock_db *plain = slot(plain_fd), *tls = slot(tls_fd);
    assert(plain && tls && plain != tls && !plain->extra && tls->extra);

    /* A second HTTPS session, which an asynchronous handler owns. */
    int async_client = connect_to(tls_port);
    assert(async_client >= 0 && httpd_server(&hd) == ESP_OK && tls_calls == 2);
    struct sock_db *async = slot(tls_fd);
    assert(async && async != tls && async->extra);
    async->for_async_req = true;

    /* A control message closes the HTTPS port. */
    s_work = close_extra;
    assert(write(ctrl[1], "w", 1) == 1);
    assert(httpd_server(&hd) == ESP_OK);
    char byte;
    assert(hd.extra_listen_fd == -1 && tls->fd == -1 && recv(tls_client, &byte, 1, 0) == 0);
    assert(plain->fd == plain_fd && async->fd == tls_fd && hd.hd_sd_active_count == 2);
    assert(connect_to(tls_port) == -1 && errno == ECONNREFUSED);

    /* A connection waits on the HTTPS port while a control message replaces
     * the port. The new listen socket has the number of the old one, and no
     * connection: the pass must not accept on it. */
    assert(httpd_set_extra_listener(&hd, tls_port, tls_opened) == ESP_OK);
    int stale = hd.extra_listen_fd;
    int waiting_client = connect_to(tls_port);
    assert(waiting_client >= 0);
    s_work = replace_extra;
    assert(write(ctrl[1], "w", 1) == 1);
    assert(httpd_server(&hd) == ESP_OK);
    assert(hd.extra_listen_fd == stale && tls_calls == 2);
    assert(async->fd == tls_fd && plain->fd == plain_fd);

    /* The new port serves in the next pass. */
    int next_client = connect_to(s_other_port);
    assert(next_client >= 0 && httpd_server(&hd) == ESP_OK && tls_calls == 3 && slot(tls_fd)->extra);
    puts("ok");
    return 0;
}
'''

TLS_HARNESS = COMMON + r'''
#define CONFIG_ESP_TLS_USING_MBEDTLS 1
#define CONFIG_ESP_TLS_SERVER_SESSION_TICKETS 1
#define ESP_ERR_NOT_FINISHED 0x10C
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_TLS_ERR_SSL_WANT_READ -0x6900
#define MBEDTLS_ERR_SSL_WANT_READ -0x6900
#define MBEDTLS_ERR_NET_RECV_FAILED -0x004C
enum { ESP_TLS_DONE = 4 };
/* Every block that the code under test allocates must be freed. */
static long blocks;
static void *counted_calloc(size_t count, size_t size) { blocks++; return calloc(count, size); }
static void counted_free(void *block) { if (block) blocks--; free(block); }
#define calloc counted_calloc
#define free counted_free
typedef struct { int magic; unsigned char *cacert_buf, *servercert_buf, *serverkey_buf; void *ticket_ctx; } esp_tls_cfg_server_t;
typedef struct { int fd; } mbedtls_net_context;
static void mbedtls_net_init(mbedtls_net_context *net) { net->fd = -1; }
typedef int (*bio_send_t)(void *ctx, const unsigned char *buf, size_t len);
typedef int (*bio_recv_t)(void *ctx, unsigned char *buf, size_t len);
/* The model of a TLS session: its handshake is two bytes of the client. As
 * in esp_tls_t, the session has its own TLS configuration. */
#define MBEDTLS_PRIVATE(member) private_##member
typedef struct { const uint16_t *groups; } mbedtls_ssl_config;
typedef struct { const mbedtls_ssl_config *MBEDTLS_PRIVATE(conf); void *bio; bio_recv_t recv; } mbedtls_ssl_context;
typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    int read, state;
    const esp_tls_cfg_server_t *cfg;
    const uint16_t *groups_at_handshake;
} esp_tls_t;
typedef void *esp_tls_error_handle_t;
typedef struct { int last_error, esp_tls_error_code, esp_tls_flags; } esp_https_server_last_error_t;
typedef struct { int user_cb_state; esp_tls_t *tls; } esp_https_server_user_cb_arg_t;
typedef void esp_https_server_user_cb(void *argument);
enum { HTTPD_SSL_USER_CB_SESS_CREATE, HTTPD_SSL_USER_CB_SESS_CLOSE, HTTPD_SSL_USER_CB_SESS_ERROR };
enum { HTTPS_SERVER_EVENT_ERROR, HTTPS_SERVER_EVENT_ON_CONNECTED, HTTPS_SERVER_EVENT_DISCONNECTED };
struct httpd_ssl_config { struct { httpd_open_func_t open_fn; } httpd; uint16_t port_secure; const uint16_t *groups; };
typedef void (*httpd_free_ctx_fn_t)(void *ctx);
@SSL_CTX_TYPE@
static void free_secure_context(void *ctx);
@TRANSPORT_CTX_TYPE@

/* The HTTP server's sessions: closing the second listener closes those that
 * no asynchronous handler owns, as httpd_set_extra_listener() does. A step
 * that fails closes its session, as httpd_sess_process() and its caller do. */
#define SLOTS 4
static struct { int fd; bool open, async; void *transport; httpd_free_ctx_fn_t free_transport; httpd_open_func_t step; } sessions[SLOTS];
static int slot(int fd)
{
    for (int i = 0; i < SLOTS; i++) if (sessions[i].open && sessions[i].fd == fd) return i;
    assert(!"no such session");
    return -1;
}
static void close_session(int fd)
{
    int i = slot(fd);
    sessions[i].open = false;
    if (sessions[i].transport) sessions[i].free_transport(sessions[i].transport);
    sessions[i].transport = NULL;
}
static httpd_open_func_t s_open;
static uint16_t s_port;
static esp_err_t s_listen_result;
static esp_err_t httpd_set_extra_listener(httpd_handle_t server, uint16_t port, httpd_open_func_t open_fn)
{
    (void)server;
    s_open = NULL;
    s_port = 0;
    for (int i = 0; i < SLOTS; i++) if (sessions[i].open && !sessions[i].async) close_session(sessions[i].fd);
    if (port == 0) return ESP_OK;
    if (s_listen_result != ESP_OK) return s_listen_result;
    s_open = open_fn;
    s_port = port;
    return ESP_OK;
}
static void httpd_sess_set_transport_ctx(httpd_handle_t server, int fd, void *ctx, httpd_free_ctx_fn_t free_fn)
{
    (void)server;
    sessions[slot(fd)].transport = ctx;
    sessions[slot(fd)].free_transport = free_fn;
}
static void *httpd_sess_get_transport_ctx(httpd_handle_t server, int fd) { (void)server; return sessions[slot(fd)].transport; }
static void httpd_sess_set_open_step(httpd_handle_t server, int fd, httpd_open_func_t step) { (void)server; sessions[slot(fd)].step = step; }
static int httpd_ssl_send(void) { return 0; }
static int httpd_ssl_recv(void) { return 0; }
static int httpd_ssl_pending(void) { return 0; }
#define httpd_sess_set_send_override(server, fd, fn) ((void)(fn))
#define httpd_sess_set_recv_override(server, fd, fn) ((void)(fn))
#define httpd_sess_set_pending_override(server, fd, fn) ((void)(fn))
static void http_dispatch_event_to_event_loop(int id, const void *data, size_t size) { (void)id; (void)data; (void)size; }
static esp_err_t esp_tls_get_error_handle(esp_tls_t *tls, esp_tls_error_handle_t *handle) { (void)tls; (void)handle; return ESP_FAIL; }
static int esp_tls_get_and_clear_last_error(esp_tls_error_handle_t handle, int *code, int *flags)
{
    (void)handle; (void)code; (void)flags; return 0;
}
/* The BIO of an open session, which waits for the bytes of a request. */
static int httpd_ssl_bio_send(void *ctx, const unsigned char *buf, size_t len) { (void)ctx; (void)buf; return (int)len; }
static int httpd_ssl_bio_recv(void *ctx, unsigned char *buf, size_t len) { (void)ctx; (void)buf; (void)len; return 0; }
static unsigned tls_sessions;
static unsigned tls_made;
static esp_err_t s_init_result;
static const esp_tls_cfg_server_t *s_handshake_cfg;
static esp_tls_t *esp_tls_init(void)
{
    tls_made++;
    esp_tls_t *tls = calloc(1, sizeof(esp_tls_t));
    if (tls) tls->ssl.MBEDTLS_PRIVATE(conf) = &tls->conf;
    return tls;
}
/* As in the SDK, the TLS context comes without its type. */
static void *esp_tls_get_ssl_context(esp_tls_t *tls) { return &tls->ssl; }
static void mbedtls_ssl_set_bio(mbedtls_ssl_context *ssl, void *ctx, bio_send_t send, bio_recv_t recv, void *timeout)
{
    (void)send; (void)timeout;
    ssl->bio = ctx;
    ssl->recv = recv;
}
static void mbedtls_ssl_conf_groups(mbedtls_ssl_config *conf, const uint16_t *groups) { conf->groups = groups; }
static esp_err_t esp_tls_server_session_init(esp_tls_cfg_server_t *cfg, int fd, esp_tls_t *tls)
{
    (void)fd;
    assert(cfg->magic == 0x5a);
    if (s_init_result != ESP_OK) return s_init_result;
    tls->cfg = cfg;
    tls_sessions++;
    return ESP_OK;
}
/* The handshake reads the certificate of the context: freed memory stops
 * here. It takes the bytes that have arrived through the session's BIO: two
 * complete it, and an 'x' is a client that it refuses. */
static int esp_tls_server_session_continue_async(esp_tls_t *tls)
{
    assert(tls->cfg->magic == 0x5a && tls->cfg->servercert_buf[0] == 'c');
    s_handshake_cfg = tls->cfg;
    /* The key exchange takes the groups that the configuration has now. */
    if (tls->read == 0) tls->groups_at_handshake = tls->conf.groups;
    while (tls->read < 2) {
        unsigned char byte;
        int got = tls->ssl.recv(tls->ssl.bio, &byte, 1);
        if (got == MBEDTLS_ERR_SSL_WANT_READ) return ESP_TLS_ERR_SSL_WANT_READ;
        if (got != 1 || byte == 'x') return -1;
        tls->read++;
    }
    return 0;
}
static esp_err_t esp_tls_set_conn_state(esp_tls_t *tls, int state) { tls->state = state; return ESP_OK; }
static void esp_tls_server_session_delete(esp_tls_t *tls)
{
    if (tls->cfg) tls_sessions--;
    free(tls);
}
static unsigned contexts_made, contexts_freed;
static unsigned char *text(const char *value)
{
    unsigned char *copy = calloc(1, strlen(value) + 1);
    memcpy(copy, value, strlen(value));
    return copy;
}
static esp_err_t create_secure_context(const struct httpd_ssl_config *config, httpd_ssl_ctx_t **ssl_ctx)
{
    (void)config;
    esp_tls_cfg_server_t *cfg = calloc(1, sizeof(*cfg));
    cfg->magic = 0x5a;
    cfg->servercert_buf = text("cert");
    cfg->serverkey_buf = text("key");
    cfg->ticket_ctx = calloc(1, 8);
    (*ssl_ctx)->tls_cfg = cfg;
    contexts_made++;
    return ESP_OK;
}
/* As in the SDK: it frees what the ticket context holds, and not the context. */
static void esp_tls_cfg_server_session_tickets_free(esp_tls_cfg_server_t *cfg) { assert(cfg->ticket_ctx); contexts_freed++; }
@SSL_CLOSE@
static httpd_ssl_ctx_t *s_listener_ctx;
@SSL_BIO_RECV_HANDSHAKE@
@SSL_LISTENER_STEP@
@SSL_LISTENER_REFUSE@
@SSL_LISTENER_OPEN@
@SSL_FREE_CONTEXT@
@SSL_UNLISTEN@
@SSL_LISTEN@

static unsigned opened_calls;
static esp_err_t s_admit;
static esp_err_t opened(httpd_handle_t server, int fd) { (void)server; (void)fd; opened_calls++; return s_admit; }
static void *const SERVER = (void *)1;
/* A new connection, as httpd_sess_new() makes its session: an open function
 * that fails leaves no session. */
static esp_err_t accept_on(int fd, bool async)
{
    int i = 0;
    while (sessions[i].open) i++;
    assert(s_open && i < SLOTS);
    sessions[i].fd = fd;
    sessions[i].open = true;
    sessions[i].async = async;
    sessions[i].step = NULL;
    esp_err_t err = s_open(SERVER, fd);
    if (err != ESP_OK) close_session(fd);
    return err;
}
static bool is_open(int fd)
{
    for (int i = 0; i < SLOTS; i++) if (sessions[i].open && sessions[i].fd == fd) return true;
    return false;
}
/* Bytes of the client have arrived: the server calls the step function. */
static esp_err_t step(int fd)
{
    int i = slot(fd);
    assert(sessions[i].step);
    esp_err_t err = sessions[i].step(SERVER, fd);
    if (err == ESP_OK) sessions[i].step = NULL;
    else if (err != ESP_ERR_NOT_FINISHED) close_session(fd);
    return err;
}
static void blocked(int signal)
{
    (void)signal;
    static const char message[] = "the handshake waited for its client\n";
    (void)!write(2, message, sizeof(message) - 1);
    _exit(4);
}
int main(void)
{
    signal(SIGALRM, blocked);
    alarm(10);
    /* The server's order of key-exchange groups, as IANA numbers. */
    static const uint16_t groups[] = {0x0017, 0x001d, 0};
    struct httpd_ssl_config config = {.httpd = {.open_fn = opened}, .port_secure = 443, .groups = groups};
    /* Each connection is one end of a pair of blocking sockets. */
    int pairs[5][2];
    for (int i = 0; i < 5; i++) assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pairs[i]) == 0);
#define FD(i) pairs[i][0]
#define CLIENT(i) pairs[i][1]

    /* A connection is a session before its handshake, and the open function
     * of the configuration has it at once. With no byte of the client, a
     * step does not wait: the server task also serves the HTTP port. */
    assert(httpd_ssl_listen(SERVER, &config) == ESP_OK && s_port == 443);
    assert(accept_on(FD(0), false) == ESP_OK && opened_calls == 1 && tls_sessions == 1);
    esp_tls_t *first_tls = ((httpd_ssl_transport_ctx_t *)sessions[slot(FD(0))].transport)->tls;
    assert(first_tls->ssl.recv == httpd_ssl_bio_recv_handshake && first_tls->read == 0);
    assert(step(FD(0)) == ESP_ERR_NOT_FINISHED && is_open(FD(0)));
    /* The handshake goes on with each part that arrives. */
    assert(write(CLIENT(0), "a", 1) == 1);
    assert(step(FD(0)) == ESP_ERR_NOT_FINISHED && first_tls->read == 1 && first_tls->state != ESP_TLS_DONE);
    assert(write(CLIENT(0), "b", 1) == 1);
    assert(step(FD(0)) == ESP_OK && first_tls->state == ESP_TLS_DONE);
    /* The handshake had the order of groups of the configuration. */
    assert(first_tls->groups_at_handshake == groups);
    /* An open session reads its requests with the server's time limits. */
    assert(first_tls->ssl.recv == httpd_ssl_bio_recv && sessions[slot(FD(0))].step == NULL);

    /* A client that the handshake refuses, and one that goes away in it. */
    assert(accept_on(FD(1), false) == ESP_OK && write(CLIENT(1), "x", 1) == 1);
    assert(step(FD(1)) == ESP_FAIL && !is_open(FD(1)) && tls_sessions == 1);
    assert(accept_on(FD(2), false) == ESP_OK && write(CLIENT(2), "a", 1) == 1);
    assert(step(FD(2)) == ESP_ERR_NOT_FINISHED);
    close(CLIENT(2));
    assert(step(FD(2)) == ESP_FAIL && !is_open(FD(2)) && tls_sessions == 1);
    /* A TLS session that cannot be made: the open function succeeds, since
     * after a failed open the server would close the admitted socket twice
     * (its close function, then httpd_accept_conn()). The session has no TLS
     * and ends at the first bytes of its client. */
    s_init_result = ESP_FAIL;
    assert(accept_on(FD(3), false) == ESP_OK && is_open(FD(3)) && tls_sessions == 1);
    assert(sessions[slot(FD(3))].transport == NULL);
    assert(write(CLIENT(3), "a", 1) == 1 && step(FD(3)) == ESP_FAIL && !is_open(FD(3)) && tls_sessions == 1);
    assert(read(FD(3), (char[1]){0}, 1) == 1);
    s_init_result = ESP_OK;
    /* A connection that the open function of the configuration refuses is
     * no session, and nothing of TLS is made for it: the refusal comes
     * before any byte of an answer. */
    unsigned made = tls_made, asked = opened_calls;
    s_admit = ESP_ERR_INVALID_ARG;
    assert(accept_on(FD(3), false) == ESP_ERR_INVALID_ARG && !is_open(FD(3)));
    assert(opened_calls == asked + 1 && tls_made == made && tls_sessions == 1);
    s_admit = ESP_OK;

    /* Stop with an open session, one in its handshake, and an asynchronous one. */
    assert(accept_on(FD(3), false) == ESP_OK && accept_on(FD(4), true) == ESP_OK && tls_sessions == 3);
    assert(httpd_ssl_unlisten(SERVER) == ESP_OK && s_port == 0);
    assert(!is_open(FD(0)) && !is_open(FD(3)) && is_open(FD(4)) && tls_sessions == 1 && contexts_freed == 0);
    close_session(FD(4));
    assert(tls_sessions == 0 && contexts_freed == 1);
    assert(httpd_ssl_unlisten(SERVER) == ESP_OK && contexts_freed == 1);

    /* Replace the certificate under an asynchronous session. */
    assert(httpd_ssl_listen(SERVER, &config) == ESP_OK && accept_on(FD(0), false) == ESP_OK);
    assert(accept_on(FD(4), true) == ESP_OK);
    assert(write(CLIENT(4), "ab", 2) == 2 && step(FD(4)) == ESP_OK);
    const esp_tls_cfg_server_t *first = s_handshake_cfg;
    assert(httpd_ssl_listen(SERVER, &config) == ESP_OK);
    assert(!is_open(FD(0)) && is_open(FD(4)) && contexts_made == 3 && contexts_freed == 1);
    assert(accept_on(FD(0), false) == ESP_OK && write(CLIENT(0), "ab", 2) == 2 && step(FD(0)) == ESP_OK);
    assert(s_handshake_cfg != first);
    close_session(FD(4));
    assert(contexts_freed == 2);
    assert(accept_on(FD(3), false) == ESP_OK && tls_sessions == 2);
    assert(httpd_ssl_unlisten(SERVER) == ESP_OK && tls_sessions == 0 && contexts_freed == 3);

    /* No session: stop frees the context at once. */
    assert(httpd_ssl_listen(SERVER, &config) == ESP_OK);
    assert(httpd_ssl_unlisten(SERVER) == ESP_OK && contexts_freed == 4);

    /* A configuration without an order of groups leaves the TLS library's. */
    config.groups = NULL;
    assert(httpd_ssl_listen(SERVER, &config) == ESP_OK && accept_on(FD(0), false) == ESP_OK);
    assert(((httpd_ssl_transport_ctx_t *)sessions[slot(FD(0))].transport)->tls->conf.groups == NULL);
    assert(httpd_ssl_unlisten(SERVER) == ESP_OK && contexts_freed == 5);
    config.groups = groups;

    /* The port cannot open: nothing is left. */
    s_listen_result = ESP_FAIL;
    assert(httpd_ssl_listen(SERVER, &config) == ESP_FAIL && contexts_made == 6 && contexts_freed == 6);
    assert(httpd_ssl_unlisten(SERVER) == ESP_OK && contexts_freed == 6);
    assert(blocks == 0);
    puts("ok");
    return 0;
}
'''

STEP_HARNESS = COMMON + r'''
#define ESP_ERR_NOT_FINISHED 0x10C
struct sock_db { int fd; httpd_open_func_t open_step_fn; bool answered; uint64_t lru_counter; };
struct httpd_data { uint64_t lru_counter; };
static unsigned requests;
static esp_err_t httpd_req_new(struct httpd_data *hd, struct sock_db *session) { (void)hd; (void)session; requests++; return ESP_OK; }
static esp_err_t httpd_req_delete(struct httpd_data *hd) { (void)hd; return ESP_OK; }
@SESS_PROCESS@

static esp_err_t s_step_result;
static unsigned steps;
static esp_err_t one_step(httpd_handle_t hd, int fd) { (void)hd; assert(fd == 7); steps++; return s_step_result; }
int main(void)
{
    struct httpd_data hd = {0};
    struct sock_db session = {.fd = 7, .open_step_fn = one_step};
    /* Bytes for a session that is not open yet go to its step function, and
     * the session stays for the next ones. */
    s_step_result = ESP_ERR_NOT_FINISHED;
    assert(httpd_sess_process(&hd, &session) == ESP_OK && steps == 1 && requests == 0);
    assert(httpd_sess_process(&hd, &session) == ESP_OK && steps == 2 && requests == 0);
    /* The step that opens the session reads no request. */
    s_step_result = ESP_OK;
    assert(httpd_sess_process(&hd, &session) == ESP_OK && steps == 3 && requests == 0);
    /* The next bytes are a request. */
    assert(httpd_sess_process(&hd, &session) == ESP_OK && steps == 3 && requests == 1 && session.answered);
    /* A step that fails closes the session. */
    session.open_step_fn = one_step;
    s_step_result = ESP_FAIL;
    assert(httpd_sess_process(&hd, &session) == ESP_FAIL && steps == 4 && requests == 1);
    puts("ok");
    return 0;
}
'''

CONTEXT_HARNESS = COMMON + r'''
#define CONFIG_ESP_TLS_SERVER_SESSION_TICKETS 1
#define ESP_ERR_NOT_SUPPORTED 0x106
/* Every block that the code under test allocates must be freed. A malloc()
 * can be made to fail. */
static long blocks;
static int s_fail_malloc_at;
static void *counted_malloc(size_t size)
{
    if (s_fail_malloc_at && --s_fail_malloc_at == 0) return NULL;
    blocks++;
    return malloc(size);
}
static void *counted_calloc(size_t count, size_t size) { blocks++; return calloc(count, size); }
static void counted_free(void *block) { if (block) blocks--; free(block); }
#define malloc counted_malloc
#define calloc counted_calloc
#define free counted_free
typedef struct {
    void *userdata, *alpn_protos, *ciphersuites_list, *ticket_ctx;
    int tls_handshake_timeout_ms, tls_version;
    const unsigned char *cacert_buf, *servercert_buf, *serverkey_buf;
    size_t cacert_bytes, servercert_bytes, serverkey_bytes;
    bool use_secure_element;
} esp_tls_cfg_server_t;
typedef void esp_https_server_user_cb(void *argument);
struct httpd_ssl_config {
    bool session_tickets, use_secure_element, use_ecdsa_peripheral;
    void *ssl_userdata, *alpn_protos, *ciphersuites_list;
    int tls_handshake_timeout_ms, tls_version;
    esp_https_server_user_cb *user_cb;
    const unsigned char *cacert_pem, *servercert, *prvtkey_pem;
    size_t cacert_len, servercert_len, prvtkey_len;
};
@SSL_CTX_TYPE@
/* As in the SDK: the ticket context holds keys of its own, and its free
 * function frees them and not the context. An init that fails leaves
 * nothing. */
typedef struct { void *keys; } ticket_ctx_t;
static esp_err_t s_tickets_init_result;
static esp_err_t esp_tls_cfg_server_session_tickets_init(esp_tls_cfg_server_t *cfg)
{
    if (s_tickets_init_result != ESP_OK) return s_tickets_init_result;
    ticket_ctx_t *ticket = calloc(1, sizeof(*ticket));
    ticket->keys = calloc(1, 32);
    cfg->ticket_ctx = ticket;
    return ESP_OK;
}
static void esp_tls_cfg_server_session_tickets_free(esp_tls_cfg_server_t *cfg)
{
    if (cfg->ticket_ctx) free(((ticket_ctx_t *)cfg->ticket_ctx)->keys);
}
@CREATE_CONTEXT@
static void free_made(httpd_ssl_ctx_t *ssl_ctx)
{
    esp_tls_cfg_server_t *cfg = ssl_ctx->tls_cfg;
    free((void *)cfg->servercert_buf);
    free((void *)cfg->serverkey_buf);
    esp_tls_cfg_server_session_tickets_free(cfg);
    free(cfg->ticket_ctx);
    free(cfg);
}
int main(void)
{
    static const unsigned char cert[] = "cert", key[] = "key";
    struct httpd_ssl_config config = {.session_tickets = true, .servercert = cert, .servercert_len = sizeof(cert),
                                      .prvtkey_pem = key, .prvtkey_len = sizeof(key)};
    httpd_ssl_ctx_t ssl_ctx = {0}, *pointer = &ssl_ctx;
    /* A context that is made holds the certificate, the key and the tickets. */
    assert(create_secure_context(&config, &pointer) == ESP_OK && blocks == 5);
    free_made(&ssl_ctx);
    assert(blocks == 0);
    /* The copy of the certificate, then that of the key cannot be made: the
     * tickets that were made before are freed with the rest. */
    for (int at = 1; at <= 2; at++) {
        s_fail_malloc_at = at;
        assert(create_secure_context(&config, &pointer) == ESP_ERR_NO_MEM);
        assert(blocks == 0);
    }
    /* Tickets that cannot be made leave nothing to free. */
    s_tickets_init_result = ESP_ERR_NO_MEM;
    assert(create_secure_context(&config, &pointer) == ESP_ERR_NO_MEM && blocks == 0);
    puts("ok");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    # The pristine SDK components, whether or not configure already patched the tree.
    archive = subprocess.check_output(
        ['git', 'archive', 'HEAD', 'components/esp_http_server', 'components/esp_https_server'], cwd=SDK)
    subprocess.run(['tar', '-x', '-C', str(work)], input=archive, check=True)
    for patch in ORDER[:ORDER.index(PATCH) + 1]:
        subprocess.run(['git', 'apply', str(ROOT / patch)], cwd=work, check=True)
    main = (work / MAIN).read_text()
    sess = (work / SESS).read_text()
    https = (work / HTTPS).read_text()
    loop = (LOOP_HARNESS
            .replace('@LISTEN_SOCKET@', function(main, 'static int httpd_listen_socket(uint16_t port, uint16_t backlog)\n{'))
            .replace('@SET_EXTRA_LISTENER@', function(main, 'esp_err_t httpd_set_extra_listener('))
            .replace('@SESS_NEW@', function(sess, 'esp_err_t httpd_sess_new('))
            .replace('@ACCEPT_CONN@', function(main, 'static esp_err_t httpd_accept_conn('))
            .replace('@SERVER@', function(main, 'static esp_err_t httpd_server(struct httpd_data *hd)\n{')))
    tls = (TLS_HARNESS
           .replace('@SSL_CTX_TYPE@', block(https, 'typedef struct httpd_ssl_ctx {', '} httpd_ssl_ctx_t;'))
           .replace('@TRANSPORT_CTX_TYPE@', block(https, 'typedef struct httpd_ssl_transport_ctx {',
                                                '} httpd_ssl_transport_ctx_t;'))
           .replace('@SSL_CLOSE@', function(https, 'static void httpd_ssl_close('))
           .replace('@SSL_BIO_RECV_HANDSHAKE@', function(https, 'static int httpd_ssl_bio_recv_handshake('))
           .replace('@SSL_LISTENER_STEP@', function(https, 'static esp_err_t httpd_ssl_listener_step('))
           .replace('@SSL_LISTENER_REFUSE@', function(https, 'static esp_err_t httpd_ssl_listener_refuse('))
           .replace('@SSL_LISTENER_OPEN@', function(https, 'static esp_err_t httpd_ssl_listener_open('))
           .replace('@SSL_FREE_CONTEXT@', function(https, 'static void free_secure_context(void *ctx)\n{'))
           .replace('@SSL_UNLISTEN@', function(https, 'esp_err_t httpd_ssl_unlisten('))
           .replace('@SSL_LISTEN@', function(https, 'esp_err_t httpd_ssl_listen(')))
    step = STEP_HARNESS.replace('@SESS_PROCESS@', function(sess, 'esp_err_t httpd_sess_process('))
    context = (CONTEXT_HARNESS
               .replace('@SSL_CTX_TYPE@', block(https, 'typedef struct httpd_ssl_ctx {', '} httpd_ssl_ctx_t;'))
               .replace('@CREATE_CONTEXT@', function(https, 'static esp_err_t create_secure_context(')))
    for name, source in (('loop', loop), ('tls', tls), ('step', step), ('context', context)):
        c = work / f'{name}.c'
        c.write_text(source)
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', str(c), '-o', str(work / name)], check=True)
        subprocess.run([str(work / name)], check=True, stdout=subprocess.DEVNULL,
                       env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})
print('Second listener: each port has its open function, a closed port closes only its sessions, '
      'a replaced port is not accepted on with the old select() result, '
      'a handshake does not wait for its client and goes on in steps, '
      'a certificate context lives as long as its last session, '
      'and a failed context frees its session tickets: PASS')
