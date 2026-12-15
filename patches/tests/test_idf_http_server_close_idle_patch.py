#!/usr/bin/env python3
from pathlib import Path
import os
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SDK = Path(os.environ.get('IDF_PATH', Path.home() / '.espressif/v6.0.2/esp-idf'))
SESS = 'components/esp_http_server/src/httpd_sess.c'
HEADER = 'components/esp_http_server/include/esp_http_server.h'
PATCHES = re.findall(r'apply_idf_patch\((patches/esp-idf-6\.0\.2-http-server-[^)]+\.patch)\)',
                     (ROOT / 'CMakeLists.txt').read_text())


def function(text, signature):
    a = text.index(signature)
    b = text.index('{', a)
    end = b + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[a:end]


HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#define CONFIG_HTTPD_WS_SUPPORT 1
#define MSG_PEEK 1
#define MSG_DONTWAIT 2
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
static TickType_t now = 100000;
static inline TickType_t xTaskGetTickCount(void) { return now; }
struct httpd_data { int unused; };
typedef struct httpd_data *httpd_handle_t;
struct sock_db { int fd; bool for_async_req; bool ws_handshake_done; size_t pending_len; bool answered;
                 TickType_t accept_tick; bool tls; };
static int unread[64];
static inline long recv_stub(int fd, void *buffer, size_t length, int flags) {
    (void)buffer; (void)length;
    assert(flags == (MSG_PEEK | MSG_DONTWAIT));
    return unread[fd];
}
#define recv recv_stub
static inline bool httpd_sess_pending(struct httpd_data *hd, struct sock_db *session) {
    (void)hd;
    return session->pending_len != 0;
}
static struct sock_db table[9];
static bool deleted[64];
static void httpd_sess_delete(struct httpd_data *hd, struct sock_db *session) {
    (void)hd;
    deleted[session->fd] = true;
    session->fd = -1;
}
typedef int (*httpd_session_enum_function)(struct sock_db *session, void *context);
static void httpd_sess_enum(struct httpd_data *hd, httpd_session_enum_function f, void *context) {
    (void)hd;
    for (int i = 0; i < 9; i++) {
        if (!f(&table[i], context)) break;
    }
}
static bool tls(httpd_handle_t handle, int fd) {
    (void)handle;
    for (int i = 0; i < 9; i++) {
        if (table[i].fd == fd) return table[i].tls;
    }
    return false;
}
SESSION_FUNCTIONS
int main(void) {
    struct httpd_data hd;
    for (int i = 0; i < 9; i++) table[i].fd = -1;
    table[0] = (struct sock_db) { .fd = 10, .tls = true, .answered = true };
    table[1] = (struct sock_db) { .fd = 11, .tls = true, .answered = true };
    table[2] = (struct sock_db) { .fd = 12, .answered = true };
    table[3] = (struct sock_db) { .fd = 13, .tls = true, .answered = true, .ws_handshake_done = true };
    table[4] = (struct sock_db) { .fd = 14, .tls = true, .answered = true };
    unread[14] = 1;
    table[5] = (struct sock_db) { .fd = 15, .tls = true, .answered = true, .pending_len = 3 };
    table[6] = (struct sock_db) { .fd = 16, .tls = true, .answered = true, .for_async_req = true };
    table[7] = (struct sock_db) { .fd = 17, .tls = true, .accept_tick = now - 5 };
    table[8] = (struct sock_db) { .fd = 18, .tls = true, .accept_tick = now - 20000 };
    size_t closed = httpd_sess_close_idle(&hd, tls);
    int wrong = 0;
    if (closed != 2) wrong |= 1;
    if (!deleted[10] || !deleted[11]) wrong |= 2;
    for (int fd = 12; fd <= 18; fd++) {
        if (deleted[fd]) wrong |= 4;
    }
    if (httpd_sess_close_idle(&hd, tls) != 0) wrong |= 8;
    if (httpd_sess_close_idle(NULL, tls) != 0 || httpd_sess_close_idle(&hd, NULL) != 0) wrong |= 16;
    printf("wrong %d\n", wrong);
    return wrong;
}
'''

with tempfile.TemporaryDirectory() as directory:
    p = Path(directory)
    archive = subprocess.check_output(['git', 'archive', 'HEAD', 'components/esp_http_server',
                                       'components/esp_https_server'], cwd=SDK)
    subprocess.run(['tar', '-x', '-C', str(p)], input=archive, check=True)
    for patch in PATCHES:
        subprocess.run(['git', 'apply', str(ROOT / patch)], cwd=p, check=True)
    session = (p / SESS).read_text()
    assert 'size_t httpd_sess_close_idle(httpd_handle_t handle, bool (*choose)(httpd_handle_t handle, int sockfd));' \
        in (p / HEADER).read_text()
    helpers = session[session.index('#define HTTPD_UNUSED_SESSION_MS'):
                      session.index(function(session, 'static bool httpd_sess_idle')) +
                      len(function(session, 'static bool httpd_sess_idle'))]
    closing = session[session.index('typedef struct {\n    struct httpd_data *hd;\n    bool (*choose)'):]
    closing = closing[:closing.index(function(closing, 'size_t httpd_sess_close_idle')) +
                      len(function(closing, 'size_t httpd_sess_close_idle'))]
    c = p / 'close_idle.c'
    c.write_text(HARNESS.replace('SESSION_FUNCTIONS', helpers + '\n' + closing))
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(p / 'close_idle')], check=True)
    result = subprocess.run([str(p / 'close_idle')], capture_output=True, text=True)
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
print('httpd_sess_close_idle: closes the idle sessions it is given, never a WebSocket, a session with a request '
      'unread or unanswered, an async one, or one that never answered a request: PASS')
