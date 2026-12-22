#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdatomic.h>
#include <setjmp.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include "cJSON.h"
#include "password_core.h"
#include "access_contract.h"
#include "device_contract.h"

typedef int esp_err_t, nvs_handle_t, portMUX_TYPE, BaseType_t, StaticSemaphore_t;
typedef void *SemaphoreHandle_t, *TaskHandle_t, *httpd_handle_t;
typedef struct { size_t size; } esp_partition_t;
typedef struct { char namespace_name[16]; } nvs_entry_info_t;
typedef unsigned *nvs_iterator_t;
typedef struct { httpd_handle_t handle; const char *uri; int method; size_t content_len;
    void *user_ctx; const char *body, *origin, *cookie; } httpd_req_t;
typedef struct { const char *uri; int method; esp_err_t (*handler)(httpd_req_t *); void *user_ctx; } httpd_uri_t;
#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_ERR_NVS_NOT_FOUND 2
#define ESP_ERR_NOT_FOUND 3
#define ESP_ERR_NVS_INVALID_LENGTH 4
#define ESP_ERR_NVS_TYPE_MISMATCH 5
#define ESP_ERR_INVALID_SIZE 6
#define ESP_ERR_NO_MEM 7
#define ESP_ERR_INVALID_STATE 8
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define JETKVM_ACCESS_HOST_NAME_CAPACITY 128U
#define JETKVM_ACCESS_EXTRA_HOST_NAMES 8U
#define EXT_RAM_BSS_ATTR
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define NVS_TYPE_ANY 0
#define ESP_PARTITION_TYPE_DATA 0
#define ESP_PARTITION_SUBTYPE_ANY 0
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) ((void)(p))
#define portEXIT_CRITICAL(p) ((void)(p))
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY 99999
#define pdMS_TO_TICKS(n) (n)
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_SPIRAM 4
#define eSetValueWithOverwrite 1
#define configTICK_RATE_HZ 100
#define CONFIG_HTTPD_MAX_URI_LEN 8192
#define HTTP_POST 1
#define HTTP_GET 2
#define HTTP_PUT 3
#define HTTP_DELETE 4
#define HTTP_HEAD 5
#define PSA_SUCCESS 0
static int psa_crypto_init(void) { return 0; }
static unsigned tick = 1;
static unsigned xTaskGetTickCount(void) { return tick; }
static int64_t esp_timer_get_time(void) { return (int64_t)tick * 1000000; }
static void vTaskDelay(unsigned n) { (void)n; }
static void vTaskDeleteWithCaps(void *p) { (void)p; }
static unsigned ulTaskNotifyTake(int clear, unsigned timeout) { (void)clear; (void)timeout; return 1; }
static void xTaskNotify(void *task, unsigned value, int mode) { (void)task; (void)value; (void)mode; }
static SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *p) { return p; }
static SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) { return (void *)1; }
static int xSemaphoreTakeRecursive(void *p, unsigned timeout) { (void)p; (void)timeout; return 1; }
static void xSemaphoreGiveRecursive(void *p) { (void)p; }
static void xSemaphoreGive(void *p) { (void)p; }
static void xSemaphoreTake(void *p, unsigned timeout) { (void)p; (void)timeout; }
static void vSemaphoreDelete(void *p) { (void)p; }
static uint8_t random_fill = 0x39;
static void esp_fill_random(void *p, size_t n) { memset(p, random_fill++, n); }
static void (*during_derive)(void);
static bool jetkvm_password_pbkdf2(const char *password, const uint8_t *salt,
    uint32_t cost, uint8_t *hash, void (*yield)(void)) {
    (void)salt; (void)cost; yield();
    if (during_derive) { void (*hook)(void) = during_derive; during_derive = NULL; hook(); }
    memset(hash, (unsigned char)password[0], 32); return true;
}
static int xTaskCreateWithCaps(void (*fn)(void *), const char *name, unsigned stack,
    void *arg, int priority, void **task, unsigned caps) {
    (void)stack; (void)priority; (void)caps;
    if (task) *task = (void *)1;
    if (!strcmp(name, "password")) fn(arg);
    return pdPASS;
}
static jmp_buf restart;
static void esp_restart(void) { longjmp(restart, 1); }
static const char *names[] = {"jk_reset", "jk_access", "jk_settings"};
static struct { uint8_t data[256]; size_t size; } records[3], staged_record;
static bool fail_save, fail_storage, fail_erase;
static unsigned cursor;
static int nvs_open(const char *name, int mode, int *handle) {
    (void)mode;
    for (unsigned i = 0; i < 3; ++i) if (!strcmp(name, names[i])) { *handle = i; return 0; }
    return ESP_ERR_NOT_FOUND;
}
static void nvs_close(int h) { (void)h; }
static int nvs_set_blob(int h, const char *key, const void *p, size_t n) {
    (void)h; (void)key; assert(n <= sizeof(staged_record.data));
    memcpy(staged_record.data, p, n); staged_record.size = n; return 0;
}
static int nvs_commit(int h) {
    if (fail_save) return ESP_FAIL;
    records[h] = staged_record; return 0;
}
static int nvs_get_blob(int h, const char *key, void *p, size_t *n) {
    (void)key;
    if (!records[h].size) return ESP_ERR_NVS_NOT_FOUND;
    if (*n < records[h].size) return ESP_ERR_NVS_INVALID_LENGTH;
    *n = records[h].size; memcpy(p, records[h].data, *n); return 0;
}
/* The extra host names are the one string the access namespace holds. */
static char stored_names[1100];
static bool names_stored;
static int nvs_set_str(int h, const char *key, const char *value) {
    assert(h == 1 && !strcmp(key, "host_names") && strlen(value) < sizeof(stored_names));
    if (fail_save) return ESP_FAIL;
    strcpy(stored_names, value); names_stored = true; return 0;
}
static int nvs_get_str(int h, const char *key, char *value, size_t *n) {
    assert(h == 1 && !strcmp(key, "host_names"));
    if (!names_stored) return ESP_ERR_NVS_NOT_FOUND;
    if (*n <= strlen(stored_names)) return ESP_ERR_NVS_INVALID_LENGTH;
    strcpy(value, stored_names); *n = strlen(stored_names) + 1; return 0;
}
/* The idle timeout is the one u16 the access namespace holds. */
static uint16_t stored_idle_minutes;
static bool idle_minutes_stored;
static int nvs_set_u16(int h, const char *key, uint16_t value) {
    assert(h == 1 && !strcmp(key, "idle_minutes"));
    if (fail_save) return ESP_FAIL;
    stored_idle_minutes = value; idle_minutes_stored = true; return 0;
}
static int nvs_get_u16(int h, const char *key, uint16_t *value) {
    assert(h == 1 && !strcmp(key, "idle_minutes"));
    if (!idle_minutes_stored) return ESP_ERR_NVS_NOT_FOUND;
    *value = stored_idle_minutes; return 0;
}
static uint8_t stored_local_disabled, stored_ts_only;
static bool local_disabled_stored, ts_only_stored;
static bool force_https_stored;
static uint8_t stored_force_https;
static int nvs_set_u8(int h, const char *key, uint8_t value) {
    assert(h == 1);
    if (fail_save) return ESP_FAIL;
    if (!strcmp(key, "force_https")) { stored_force_https = value; force_https_stored = true; return 0; }
    assert(!strcmp(key, "local_disabled"));
    stored_local_disabled = value; local_disabled_stored = true; return 0;
}
static int nvs_get_u8(int h, const char *key, uint8_t *value) {
    assert(h == 1);
    if (!strcmp(key, "force_https")) {
        if (!force_https_stored) return ESP_ERR_NVS_NOT_FOUND;
        *value = stored_force_https; return 0;
    }
    bool ts_only = !strcmp(key, "ts_only");
    assert(ts_only || !strcmp(key, "local_disabled"));
    if (!(ts_only ? ts_only_stored : local_disabled_stored)) return ESP_ERR_NVS_NOT_FOUND;
    *value = ts_only ? stored_ts_only : stored_local_disabled; return 0;
}
static int nvs_erase_key(int h, const char *key) {
    if (h == 1 && !strcmp(key, "ts_only")) {
        if (fail_erase) return ESP_FAIL;
        if (!ts_only_stored) return ESP_ERR_NVS_NOT_FOUND;
        ts_only_stored = false; return 0;
    }
    staged_record.size = 0; return 0;
}
static int nvs_erase_all(int h) {
    if (h == 1) idle_minutes_stored = local_disabled_stored = ts_only_stored = force_https_stored = false;
    staged_record.size = 0; return 0;
}
static int seek(nvs_iterator_t *p) {
    while (cursor < 3 && !records[cursor].size) ++cursor;
    *p = cursor < 3 ? &cursor : NULL; return *p ? 0 : ESP_ERR_NVS_NOT_FOUND;
}
static int nvs_entry_find(const char *partition, const char *ns, int type, nvs_iterator_t *p) {
    (void)partition; (void)ns; (void)type; cursor = 0; return seek(p);
}
static int nvs_entry_next(nvs_iterator_t *p) { ++cursor; return seek(p); }
static void nvs_entry_info(nvs_iterator_t p, nvs_entry_info_t *info) { strcpy(info->namespace_name, names[*p]); }
static void nvs_release_iterator(nvs_iterator_t p) { (void)p; }
static const esp_partition_t *esp_partition_find_first(int type, int sub, const char *label) {
    (void)type; (void)sub; (void)label; static const esp_partition_t p = {4096}; return &p;
}
static int esp_partition_erase_range(const esp_partition_t *p, size_t start, size_t length) {
    (void)p; (void)start; (void)length; return fail_storage;
}
/* The reset erases only blocks that do not read blank; the fake storage holds
 * data everywhere, so every block goes through esp_partition_erase_range. */
static int esp_partition_read(const esp_partition_t *p, size_t offset, void *out, size_t size) {
    (void)p; (void)offset; memset(out, 0, size); return 0;
}
static void *heap_caps_malloc(size_t size, unsigned caps) { (void)caps; return malloc(size); }
static void heap_caps_free(void *ptr) { free(ptr); }
static httpd_uri_t routes[16];
static unsigned route_count;
static char response[2048], response_status[64], response_cookie[192], response_type[64];
static char response_location[CONFIG_HTTPD_MAX_URI_LEN + 274];
static bool response_close; static esp_err_t last_result;
static esp_err_t httpd_register_uri_handler(void *server, const httpd_uri_t *route) {
    (void)server; assert(route_count < 16); routes[route_count++] = *route; return 0;
}
static esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *value) { (void)req; strcpy(response_status, value); return 0; }
static esp_err_t httpd_resp_set_type(httpd_req_t *req, const char *value) { (void)req; strcpy(response_type, value); return 0; }
static esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *name, const char *value) {
    (void)req; if (!strcmp(name, "Set-Cookie")) strcpy(response_cookie, value);
    if (!strcmp(name, "Location")) strcpy(response_location, value);
    if (!strcmp(name, "Connection") && !strcmp(value, "close")) response_close = true;
    return 0;
}
static esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *value) { (void)req; strcpy(response, value); return 0; }
static size_t httpd_req_get_hdr_value_len(httpd_req_t *req, const char *name) {
    const char *value = !strcmp(name, "Origin") ? req->origin : !strcmp(name, "Cookie") ? req->cookie : NULL;
    return value ? strlen(value) : 0;
}
static const char *host_header = "mini.local", *accept_header;
static esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *req, const char *name, char *buffer, size_t capacity) {
    const char *value = !strcmp(name, "Host") ? host_header : !strcmp(name, "Accept") ? accept_header :
        !strcmp(name, "Origin") ? req->origin : req->cookie;
    if (!value || strlen(value) >= capacity) return ESP_FAIL;
    strcpy(buffer, value); return 0;
}
static int httpd_req_recv(httpd_req_t *req, char *buffer, size_t n) { memcpy(buffer, req->body, n); return n; }
static const char *client_ip = "192.0.2.1";
static int httpd_req_to_sockfd(httpd_req_t *req) { (void)req; return 1; }
/* A connection of the HTTPS port has its TLS session as transport context. */
static bool tls_connection;
static void *httpd_sess_get_transport_ctx(void *server, int fd) {
    assert(server == (void *)1 && fd == 1);
    return tls_connection ? &tls_connection : NULL;
}
static int test_getpeername(int fd, struct sockaddr *peer, socklen_t *size) {
    (void)fd; (void)size;
    struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)peer;
    struct sockaddr_in *v4 = (struct sockaddr_in *)peer;
    memset(peer, 0, sizeof(struct sockaddr_storage));
    peer->sa_family = strchr(client_ip, ':') ? AF_INET6 : AF_INET;
    return inet_pton(peer->sa_family, client_ip, peer->sa_family == AF_INET ?
        (void *)&v4->sin_addr : (void *)&v6->sin6_addr) == 1 ? 0 : -1;
}
#define getpeername test_getpeername
static const char *server_ip = "192.0.2.10";
/* The listener's other open connections, by the address each arrived on;
 * the socket of a request (1) arrived on server_ip. closed_sockets has the
 * ones that the device shut down. */
#define OPEN_SOCKETS 8
static const char *socket_ips[OPEN_SOCKETS];
static bool closed_sockets[OPEN_SOCKETS];
static int test_getsockname(int fd, struct sockaddr *local, socklen_t *size) {
    (void)size;
    const char *ip = fd >= 0 && fd < OPEN_SOCKETS && socket_ips[fd] ? socket_ips[fd] : server_ip;
    memset(local, 0, sizeof(struct sockaddr_storage));
    local->sa_family = strchr(ip, ':') ? AF_INET6 : AF_INET;
    return inet_pton(local->sa_family, ip, local->sa_family == AF_INET ?
        (void *)&((struct sockaddr_in *)local)->sin_addr :
        (void *)&((struct sockaddr_in6 *)local)->sin6_addr) == 1 ? 0 : -1;
}
#define getsockname test_getsockname
static esp_err_t httpd_get_client_list(void *server, size_t *count, int *sockets) {
    (void)server;
    size_t open = 0;
    for (int fd = 0; fd < OPEN_SOCKETS; ++fd) if (socket_ips[fd]) { assert(open < *count); sockets[open++] = fd; }
    *count = open; return 0;
}
static int test_shutdown(int fd, int how) {
    assert(how == SHUT_RDWR && fd >= 0 && fd < OPEN_SOCKETS); closed_sockets[fd] = true; return 0;
}
#define shutdown test_shutdown
/* HTTPD runs queued work on its own task; here it runs at once. */
static esp_err_t httpd_queue_work(void *server, void (*work)(void *), void *argument) {
    assert(server == (void *)1); work(argument); return 0;
}
/* The Mini's Tailscale address, or NULL while it has none. */
static const char *tailscale_ip;
static bool tailscale_address(uint8_t ipv4[4]) {
    return tailscale_ip && inet_pton(AF_INET, tailscale_ip, ipv4) == 1;
}
/* PRODUCTION_IMPLEMENTATIONS */

static void assert_status(bool setup, bool pending, bool error) {
    char json[512];
    assert(p4_device_status_json(jetkvm_access_is_setup(), jetkvm_factory_reset_pending(),
                                jetkvm_factory_reset_error(), "jetkvm-mini-ethernet",
                                json, sizeof(json)));
    cJSON *status = cJSON_Parse(json); assert(status);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(status, "isSetup")) == setup);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(status, "factoryResetPending")) == pending);
    assert(cJSON_IsString(cJSON_GetObjectItem(status, "factoryResetError")) == error);
    cJSON_Delete(status);
}
static void reboot_runtime(void) {
    s_mutex = NULL; memset(s_listeners, 0, sizeof(s_listeners));
    s_password_busy = false; memset(s_login_limits, 0, sizeof(s_login_limits));
    memset(s_token, 0, sizeof(s_token)); route_count = 0;
    memset(s_expired_token, 0, sizeof(s_expired_token));
    atomic_store(&s_expired_epoch, 0); atomic_store(&s_last_activity, 0);
    s_busy = false; s_restart_task = NULL;
    memset(&s_intent, 0, sizeof(s_intent));
    atomic_store(&s_state, RESET_IDLE);
}
static size_t own_names(char (*names)[JETKVM_ACCESS_HOST_NAME_CAPACITY], size_t capacity) {
    static const char *const own[] = {"mini", "mini-ts.tail0.ts.net."};
    size_t count = 0;
    for (; count < capacity && count < 2; ++count) strcpy(names[count], own[count]);
    return count;
}
static bool lease_bound;
static const char *lease_host = "", *lease_domain = "", *lease_hostname = "";
static bool lease_names(char host[JETKVM_ACCESS_HOST_NAME_CAPACITY], char domain[JETKVM_ACCESS_HOST_NAME_CAPACITY],
                        char hostname[JETKVM_ACCESS_HOST_NAME_CAPACITY]) {
    assert(strlen(lease_host) < JETKVM_ACCESS_HOST_NAME_CAPACITY && strlen(lease_domain) < JETKVM_ACCESS_HOST_NAME_CAPACITY);
    strcpy(host, lease_bound ? lease_host : ""); strcpy(domain, lease_bound ? lease_domain : "");
    strcpy(hostname, lease_bound ? lease_hostname : "");
    return lease_bound;
}
static void set_lease(const char *host, const char *domain, const char *hostname) {
    lease_bound = true; lease_host = host; lease_domain = domain; lease_hostname = hostname;
}
/* The mDNS TXT record follows the setup state through this listener. */
static unsigned setup_notices;
static void setup_noticed(void) {
    assert(jetkvm_access_is_setup());
    ++setup_notices;
}
static void start_access(void) {
    jetkvm_access_set_host_names(own_names);
    jetkvm_access_set_setup_listener(setup_noticed);
    assert(jetkvm_access_init(NULL) == ESP_OK);
    assert(jetkvm_access_attach((void *)1) == ESP_OK);
}
static int request(const char *uri, int method, const char *body, const char *origin, const char *cookie) {
    strcpy(response_status, "200 OK"); response[0] = response_cookie[0] = response_type[0] = 0; response_close = false; response_location[0] = 0;
    for (unsigned i = 0; i < route_count; ++i) if (strlen(routes[i].uri) == strcspn(uri, "?") &&
        !strncmp(routes[i].uri, uri, strlen(routes[i].uri)) && routes[i].method == method) {
        httpd_req_t req = {.handle = (void *)1, .uri = uri, .method = method,
            .content_len = strlen(body), .body = body, .origin = origin, .cookie = cookie,
            .user_ctx = routes[i].user_ctx};
        last_result = routes[i].handler(&req); return atoi(response_status);
    }
    return 404;
}
#define SETUP(body) request("/device/setup", HTTP_POST, body, "http://mini.local", NULL)
static void competing_setup(void) {
    assert(SETUP("{\"localAuthMode\":\"noPassword\"}") == 429);
}
static void reset_during_setup(void) {
    assert(!jetkvm_factory_reset_request(NULL));
}
static esp_err_t answer_ok(httpd_req_t *req) { return httpd_resp_sendstr(req, "{}"); }
static int device_request(void) {
    const httpd_uri_t device = {.uri = "/device", .method = HTTP_GET, .handler = answer_ok};
    if (route_count == 6) assert(jetkvm_access_register((void *)1, &device) == ESP_OK);
    return request("/device", HTTP_GET, "", NULL, NULL);
}
/* A DNS-rebinding page sends its own name as Host and as Origin, or no
 * Origin from a non-browser client. Each request is answered or refused 421
 * on a guarded route, a public route and the signaling WebSocket alike. */
static void check_host(const char *host, bool answered) {
    char origin[300];
    snprintf(origin, sizeof(origin), "http://%s", host);
    host_header = host;
    httpd_req_t socket = {.handle = (void *)1, .uri = "/webrtc/signaling/client",
        .method = HTTP_GET, .origin = origin};
    assert((request("/device", HTTP_GET, "", origin, NULL) == 200) == answered);
    assert((request("/device", HTTP_GET, "", NULL, NULL) == 421) == !answered);
    assert((request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 421) == !answered);
    assert((jetkvm_access_check_request(&socket, true) == ESP_OK) == answered);
    host_header = "mini.local";
}
/* What a refused name gets: a browser that opens a page gets the help page,
 * every other request the JSON with its hint. A page under a foreign name can
 * read both, so neither has the address, a name of the Mini or the sent name. */
static void check_refusal_body(bool page) {
    assert(atoi(response_status) == 421);
    assert(!strcmp(response_type, page ? "text/html; charset=utf-8" : "application/json"));
    assert(!strstr(response, "192.0.2.10") && !strstr(response, "evil") && !strstr(response, "mini"));
    assert(strstr(response, "Other Names for This KVM") && strstr(response, "The screen of the KVM shows the IP address."));
    if (page) {
        assert(!strncmp(response, "<!doctype html>", 15) && !strstr(response, "<script") &&
               !strstr(response, "href") && !strstr(response, "src="));
        return;
    }
    cJSON *json = cJSON_Parse(response); assert(json);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(json, "error")), "Unknown host"));
    assert(cJSON_IsString(cJSON_GetObjectItem(json, "hint")));
    cJSON_Delete(json);
}
static void check_refusal(void) {
    static const struct { const char *accept; bool page; } gets[] = {
        {NULL, false}, {"*/*", false}, {"application/json, text/plain, */*", false},
        {"text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,*/*;q=0.8", true},
        {"application/xhtml+xml, TEXT/HTML;q=0.9", true}};
    host_header = "evil.example";
    for (size_t i = 0; i < sizeof(gets) / sizeof(gets[0]); ++i) {
        accept_header = gets[i].accept;
        assert(request("/device", HTTP_GET, "", NULL, NULL) == 421 && !response_close);
        check_refusal_body(gets[i].page);
    }
    /* A request with a body, and one that asks for no page, gets the JSON
     * although its Accept names text/html. The body makes the answer close. */
    accept_header = "text/html";
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 421 && response_close);
    check_refusal_body(false);
    httpd_req_t head = {.handle = (void *)1, .uri = "/", .method = HTTP_HEAD};
    response_type[0] = 0;
    assert(jetkvm_access_check_host(&head) != ESP_OK);
    check_refusal_body(true);
    /* An Accept that does not fit the buffer counts as no page request. */
    static char long_accept[400];
    memset(long_accept, 'a', sizeof(long_accept) - 1);
    memcpy(long_accept, "text/html,", 10);
    accept_header = long_accept;
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 421);
    check_refusal_body(false);
    accept_header = NULL; host_header = "mini.local";
}
static void complete_reset(void) {
    reboot_runtime();
    assert(jetkvm_factory_reset_boot_begin(NULL) == ESP_OK);
    assert(jetkvm_factory_reset_finish(ESP_OK) == ESP_OK);
    start_access();
    assert_status(false, false, false);
    assert(!records[1].size && !records[2].size);
}

static unsigned revocations;
static void count_revocation(void) { ++revocations; }
static int device_get(const char *cookie) { return request("/device", HTTP_GET, "", NULL, cookie); }
static void restart_with_revocation_counter(void) {
    const httpd_uri_t device = {.uri = "/device", .method = HTTP_GET, .handler = answer_ok};
    reboot_runtime(); jetkvm_access_set_host_names(own_names);
    assert(jetkvm_access_init(count_revocation) == ESP_OK);
    assert(jetkvm_access_attach((void *)1) == ESP_OK);
    assert(jetkvm_access_register((void *)1, &device) == ESP_OK);
}
#define MINUTE_TICKS (60U * configTICK_RATE_HZ)
/* Upstream #1788: a local login with a password and a timeout expires after
 * that time without activity. Activity is a protected HTTP request (not the
 * signaling socket) or input that the transport reports; expiry ends the
 * session's epoch, and the old cookie then gets session_expired. */
static void idle_timeout(void) {
    memset(records, 0, sizeof(records)); idle_minutes_stored = false;
    restart_with_revocation_counter();
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 201);
    char cookie[192]; strcpy(cookie, response_cookie);
    assert(jetkvm_access_get_idle_minutes() == 0);
    /* Off by default: a day without activity keeps the login. */
    tick += 24 * 60 * MINUTE_TICKS;
    assert(!jetkvm_access_expire_idle() && device_get(cookie) == 200);

    assert(jetkvm_access_set_idle_minutes(JETKVM_ACCESS_MAX_IDLE_MINUTES + 1));
    assert(jetkvm_access_get_idle_minutes() == 0);
    fail_save = true;
    assert(jetkvm_access_set_idle_minutes(5));
    fail_save = false;
    assert(jetkvm_access_get_idle_minutes() == 0);
    assert(!jetkvm_access_set_idle_minutes(5) && jetkvm_access_get_idle_minutes() == 5);
    /* The change counts as activity, and so does each protected request. */
    tick += 5 * MINUTE_TICKS - 1;
    assert(device_get(cookie) == 200);
    tick += 5 * MINUTE_TICKS - 1;
    assert(!jetkvm_access_expire_idle());
    /* Input keeps the login; signaling traffic does not. */
    jetkvm_access_note_activity();
    tick += 5 * MINUTE_TICKS - 1;
    httpd_req_t socket = {.handle = (void *)1, .uri = "/webrtc/signaling/client",
        .method = HTTP_GET, .origin = "http://mini.local", .cookie = cookie};
    assert(jetkvm_access_check_request(&socket, true) == ESP_OK);
    uint32_t epoch = jetkvm_access_request_epoch(&socket);
    assert(jetkvm_access_epoch_valid(epoch) && !jetkvm_access_epoch_expired(epoch));
    unsigned revoked = revocations;
    tick += 1;
    /* The sweep expires the login without a request and ends the epoch. */
    assert(jetkvm_access_expire_idle());
    assert(revocations == revoked + 1);
    assert(!jetkvm_access_epoch_valid(epoch) && jetkvm_access_epoch_expired(epoch));
    assert(!jetkvm_access_expire_idle() && revocations == revoked + 1);
    assert(device_get(cookie) == 401);
    assert(strstr(response, "\"code\":\"session_expired\""));
    assert(jetkvm_access_check_request(&socket, true) == ESP_ERR_INVALID_STATE);
    assert(strstr(response, "session_expired"));
    /* A request without the expired cookie is only unauthorized. */
    assert(device_get(NULL) == 401 && !strstr(response, "session_expired"));
    /* A new login works and is new activity. */
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 200);
    strcpy(cookie, response_cookie);
    assert(device_get(cookie) == 200);
    /* A request after the timeout expires the login itself. */
    tick += 5 * MINUTE_TICKS;
    epoch = atomic_load(&s_epoch);
    revoked = revocations;
    assert(device_get(cookie) == 401 && strstr(response, "session_expired"));
    assert(jetkvm_access_epoch_expired(epoch) && revocations == revoked + 1);
    /* Input keeps a session past the cookie's 7 days; the timeout still ends
     * it when it goes idle. */
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 200);
    strcpy(cookie, response_cookie);
    epoch = atomic_load(&s_epoch);
    tick += 7 * 24 * 60 * MINUTE_TICKS;
    jetkvm_access_note_activity();
    assert(!jetkvm_access_expire_idle() && jetkvm_access_epoch_valid(epoch));
    tick += 5 * MINUTE_TICKS;
    assert(jetkvm_access_expire_idle() && jetkvm_access_epoch_expired(epoch));
    assert(device_get(cookie) == 401 && strstr(response, "session_expired"));
    /* The timeout is stored; the token is not, so a restart ends the login. */
    restart_with_revocation_counter();
    assert(jetkvm_access_get_idle_minutes() == 5);
    assert(device_get(cookie) == 401 && !strstr(response, "session_expired"));
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 200);
    strcpy(cookie, response_cookie);
    /* Without a password the login never expires. */
    assert(request("/auth/local-password", HTTP_DELETE, "{\"password\":\"12345678\"}", NULL, cookie) == 200);
    tick += 60 * MINUTE_TICKS;
    assert(!jetkvm_access_expire_idle() && device_get(NULL) == 200);
    assert(!jetkvm_access_set_idle_minutes(0));
    memset(records, 0, sizeof(records)); idle_minutes_stored = false;
}

/* The HTTP cookie that a browser holds after each answer. A browser applies
 * the Set-Cookie of a refused WebSocket upgrade but cannot read its body. */
static char jar[192];
static void keep_cookie(void) {
    if (!response_cookie[0]) return;
    if (strstr(response_cookie, "Max-Age=0;")) jar[0] = 0;
    else snprintf(jar, sizeof(jar), "%.*s", (int)strcspn(response_cookie, ";"), response_cookie);
}
static int page_load(void) {
    int status = device_get(jar[0] ? jar : NULL);
    keep_cookie();
    return status;
}
static bool page_load_says_expired(void) {
    return page_load() == 401 && strstr(response, "\"code\":\"session_expired\"");
}
static esp_err_t signaling_reconnect(void) {
    httpd_req_t socket = {.handle = (void *)1, .uri = "/webrtc/signaling/client",
        .method = HTTP_GET, .origin = "http://mini.local", .cookie = jar[0] ? jar : NULL};
    response[0] = response_cookie[0] = 0;
    esp_err_t err = jetkvm_access_check_request(&socket, true);
    keep_cookie();
    return err;
}
static void log_in(void) {
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, jar) == 200);
    keep_cookie();
}
/* Upstream #1830: each request with the cookie of an ended login gets the
 * session_expired code, whichever request comes first, until the next expiry
 * or a restart. The ended token authorizes nothing. */
static void expired_login_keeps_its_reason(void) {
    static const char *const orders[] = {"S", "P", "SP", "PS", "SS"};
    char ended[192];
    for (size_t i = 0; i < sizeof(orders) / sizeof(orders[0]); ++i) {
        memset(records, 0, sizeof(records)); idle_minutes_stored = false;
        restart_with_revocation_counter();
        assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 201);
        jar[0] = 0; keep_cookie();
        assert(!jetkvm_access_set_idle_minutes(5));
        tick += 5 * MINUTE_TICKS;
        for (const char *first = orders[i]; *first; ++first)
            assert(*first == 'S' ? signaling_reconnect() == ESP_ERR_INVALID_STATE : page_load() == 401);
        assert(page_load_says_expired());
        tick += 60 * MINUTE_TICKS;
        assert(signaling_reconnect() == ESP_ERR_INVALID_STATE && page_load_says_expired());

        strcpy(ended, jar);
        log_in();
        assert(strcmp(jar, ended) && page_load() == 200 && signaling_reconnect() == ESP_OK);
        assert(device_get(ended) == 401 && strstr(response, "session_expired"));
    }
    tick += 5 * MINUTE_TICKS;
    assert(page_load_says_expired());
    assert(device_get(ended) == 401 && !strstr(response, "session_expired"));
    strcpy(ended, jar);
    log_in();
    assert(request("/auth/password-local", HTTP_PUT,
        "{\"oldPassword\":\"12345678\",\"newPassword\":\"23456789\"}", NULL, jar) == 200);
    keep_cookie();
    assert(page_load() == 200);
    assert(request("/auth/logout", HTTP_POST, "", NULL, jar) == 200);
    keep_cookie();
    assert(!jar[0] && page_load() == 401 && !strstr(response, "session_expired"));
    assert(device_get(ended) == 401 && strstr(response, "session_expired"));
    memset(records, 0, sizeof(records)); idle_minutes_stored = false;
}

int main(void) {
    idle_timeout();
    expired_login_keeps_its_reason();
    reboot_runtime(); assert(!jetkvm_factory_reset_boot_begin(NULL)); start_access();
    assert_status(false, false, false);
    /* Before setup only the setup routes answer: every other guarded route,
     * the signaling WebSocket and a password change are refused. */
    assert(device_request() == 401 && strstr(response, "Setup required"));
    httpd_req_t socket = {.handle = (void *)1, .uri = "/webrtc/signaling/client",
        .method = HTTP_GET, .origin = "http://mini.local"};
    assert(jetkvm_access_check_request(&socket, true) == ESP_ERR_INVALID_STATE);
    assert(request("/auth/password-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 401);
    assert_status(false, false, false);
    assert(SETUP("{}") == 400);
    assert(SETUP("{\"localAuthMode\":\"invalid\"}") == 400);
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"short\"}") == 400);
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\\u0000tail\"}") == 400);
    assert(SETUP("{\"localAuthMode\":\"noPassword\",\"password\":\"12345678\"}") == 400);
    assert(request("/device/setup", HTTP_POST, "{\"localAuthMode\":\"noPassword\"}", "https://evil.test", NULL) == 403);
    assert_status(false, false, false);
    assert(setup_notices == 0);
    fail_save = true;
    assert(SETUP("{\"localAuthMode\":\"noPassword\"}") == 500);
    assert_status(false, false, false);
    assert(setup_notices == 0);
    fail_save = false;
    assert(SETUP("{\"localAuthMode\":\"noPassword\"}") == 201);
    assert(setup_notices == 1);
    assert(!jetkvm_access_password_enabled()); assert_status(true, false, false);
    assert(device_request() == 200);
    assert(jetkvm_access_check_request(&socket, true) == ESP_OK);
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 409);
    assert(setup_notices == 1);
    reboot_runtime(); start_access(); assert_status(true, false, false);
    records[2].size = 8; /* A saved non-default device setting. */
    assert(!jetkvm_factory_reset_request(NULL)); assert_status(true, true, false);
    reboot_runtime(); assert(!jetkvm_factory_reset_boot_begin(NULL));
    assert(jetkvm_factory_reset_finish(ESP_FAIL) != ESP_OK); start_access();
    assert_status(false, true, true); assert(!records[2].size);
    assert(SETUP("{\"localAuthMode\":\"noPassword\"}") == 409);
    complete_reset();
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 201);
    assert(jetkvm_access_password_enabled()); assert_status(true, false, false);
    assert(response_cookie[0]);
    assert(setup_notices == 2);
    assert(SETUP("{\"localAuthMode\":\"noPassword\"}") == 409);
    reboot_runtime(); start_access(); assert_status(true, false, false);
    assert(jetkvm_access_password_enabled());
    /* Public login must reject deep JSON before password verification, even
     * if the nested member is unused. The body fits the 1024-byte buffer. */
    char nested[1024];
    const int depths[] = {CJSON_NESTING_LIMIT, 400};
    for (size_t i = 0; i < sizeof(depths) / sizeof(depths[0]); ++i) {
        int depth = depths[i];
        size_t used = (size_t)sprintf(nested, "{\"password\":\"12345678\",\"unused\":");
        memset(nested + used, '[', depth); used += depth;
        nested[used++] = '0';
        memset(nested + used, ']', depth); used += depth;
        strcpy(nested + used, "}");
        assert(request("/auth/login-local", HTTP_POST, nested, NULL, NULL) == 400);
        assert(!response_cookie[0]);
    }
    /* Upstream contract: five wrong passwords in a row answer 401 without any
     * delay, the sixth attempt is locked out for fifteen minutes, and the
     * lockout also blocks the correct password until it expires. */
    for (int i = 0; i < 5; ++i)
        assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"wrongpass\"}", NULL, NULL) == 401);
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"wrongpass\"}", NULL, NULL) == 429);
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 429);
    tick += 15 * 60 - 1;
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 429);
    tick += 1;
    /* The close header and the handler result agree: a rejected body closes,
     * a bodiless 401 keeps its connection. */
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"wrongpass\"}", NULL, NULL) == 401);
    assert(response_close && last_result == ESP_FAIL);
    assert(request("/auth/local-password", HTTP_DELETE, "", NULL, NULL) == 401);
    assert(!response_close && last_result == ESP_OK);
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"wrongpass\"}", NULL, NULL) == 401);
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 200);
    char cookie[192]; strcpy(cookie, response_cookie);
    assert(request("/auth/local-password", HTTP_DELETE, "{\"password\":\"12345678\"}", NULL, cookie) == 200);
    assert_status(true, false, false); assert(!jetkvm_access_password_enabled());
    reboot_runtime(); start_access(); assert_status(true, false, false);
    assert(!jetkvm_factory_reset_request(NULL)); complete_reset();
    assert(!jetkvm_access_password_enabled());
    /* Incomplete final cleanup must not allow new setup after access data is erased. */
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 201);
    assert(!jetkvm_factory_reset_request(NULL));
    reboot_runtime(); assert(!jetkvm_factory_reset_boot_begin(NULL));
    assert(jetkvm_factory_reset_finish(ESP_FAIL) != ESP_OK);
    start_access(); assert_status(false, true, true);
    fail_storage = true; reboot_runtime(); assert(jetkvm_factory_reset_boot_begin(NULL) != ESP_OK);
    start_access(); assert_status(false, true, true);
    assert(SETUP("{\"localAuthMode\":\"noPassword\"}") == 409);
    listener((void *)1)->request_epoch = atomic_load(&s_epoch);
    assert(request("/device/setup?retry=1", HTTP_POST, "{\"localAuthMode\":\"noPassword\"}", NULL, NULL) == 409);
    fail_storage = false; reboot_runtime(); assert(!jetkvm_factory_reset_boot_begin(NULL));
    assert(!jetkvm_factory_reset_finish(ESP_OK));
    start_access(); assert_status(false, false, false);
    during_derive = competing_setup;
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 201);
    assert(jetkvm_access_password_enabled());
    assert(!jetkvm_factory_reset_request(NULL)); complete_reset();
    during_derive = reset_during_setup;
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 400);
    assert_status(false, true, false);
    complete_reset();
    fail_save = true;
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 500);
    assert_status(false, false, false);
    assert(!jetkvm_access_password_enabled());
    fail_save = false;
    /* Lockout is per peer for IPv4 and IPv6. A retained session can change
     * and disable its password without clearing another client's lockout. */
    for (int family = 0; family < 2; ++family) {
        memset(records, 0, sizeof(records)); reboot_runtime(); start_access();
        client_ip = family ? "2001:db8::1" : "192.0.2.1";
        assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 201);
        strcpy(cookie, response_cookie);
        for (int i = 0; i < 5; ++i)
            assert(request("/auth/login-local?test=1", HTTP_POST, "{\"password\":\"wrongpass\"}", NULL, NULL) == 401);
        assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 429);
        unsigned notices = setup_notices;
        assert(request("/auth/password-local", HTTP_PUT,
            "{\"oldPassword\":\"12345678\",\"newPassword\":\"23456789\"}", NULL, cookie) == 200);
        /* A password change on a set-up device is no setup. */
        assert(setup_notices == notices);
        strcpy(cookie, response_cookie);
        assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"23456789\"}", NULL, NULL) == 429);
        if (!family) {
            client_ip = "::ffff:192.0.2.1";
            assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"23456789\"}", NULL, NULL) == 429);
        }
        client_ip = family ? "2001:db8::2" : "192.0.2.2";
        assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"23456789\"}", NULL, NULL) == 200);
        strcpy(cookie, response_cookie);
        client_ip = family ? "2001:db8::1" : "192.0.2.1";
        assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"23456789\"}", NULL, NULL) == 429);
        assert(request("/auth/local-password", HTTP_DELETE, "{\"password\":\"23456789\"}", NULL, cookie) == 200);
        assert(!jetkvm_access_password_enabled());
    }
    memset(s_login_limits, 0, sizeof(s_login_limits));
    char ip[32];
    for (unsigned i = 0; i < 32; ++i) {
        snprintf(ip, sizeof(ip), "192.0.2.%u", i + 1); client_ip = ip;
        login_limit_t *entry = login_limit(NULL); assert(entry);
        entry->next_attempt_us = esp_timer_get_time() + LOGIN_LOCKOUT_US;
    }
    client_ip = "192.0.2.99"; assert(!login_limit(NULL));
    client_ip = "192.0.2.1"; assert(login_limit(NULL)->next_attempt_us > esp_timer_get_time());
    tick += 60 * 60;
    client_ip = "192.0.2.99"; assert(login_limit(NULL));
    /* Legacy password records remain configured; corruption never opens setup. */
    jetkvm_password_record_t legacy; jetkvm_password_defaults(&legacy); legacy.enabled = 1;
    memcpy(records[1].data, &legacy, sizeof(legacy)); records[1].size = sizeof(legacy);
    reboot_runtime(); start_access(); assert_status(true, false, false);
    records[1].data[0] ^= 1; reboot_runtime(); assert(jetkvm_access_init(NULL) != ESP_OK);
    memset(records, 0, sizeof(records)); reboot_runtime(); start_access();
    assert(SETUP("{\"localAuthMode\":\"noPassword\"}") == 201);
    const httpd_uri_t device = {.uri = "/device", .method = HTTP_GET, .handler = answer_ok};
    assert(jetkvm_access_register((void *)1, &device) == ESP_OK);
    const char *const answered[] = {"mini.local", "MINI.Local.", "mini", "mini:8080",
        "mini-ts.tail0.ts.net", "192.0.2.10", "192.0.2.10:80"};
    const char *const refused[] = {"evil.example", "evil.example:80", "mini.local.evil.example",
        "mini.evil.example", "evil-mini.local", "192.0.2.11", "192.0.2.10:", "192.0.2.10:8x",
        "[192.0.2.10]", "", "mini.local:80:80"};
    for (size_t i = 0; i < sizeof(answered) / sizeof(answered[0]); ++i) check_host(answered[i], true);
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i) check_host(refused[i], false);
    server_ip = "::ffff:192.0.2.10"; check_host("192.0.2.10", true);
    server_ip = "192.0.2.10"; check_host("[::ffff:192.0.2.10]", true); check_host("[::ffff:192.0.2.11]", false);
    server_ip = "2001:db8::10";
    check_host("[2001:db8::10]", true); check_host("[2001:db8::10]:80", true);
    check_host("2001:db8::10", false); check_host("[2001:db8::11]", false);
    check_host("[2001:db8::10", false); check_host("192.0.2.10", false);
    /* One server has the HTTP and the HTTPS port. A connection of the HTTP
     * port takes http:// and https:// with the Host: a reverse proxy that
     * ends TLS connects to it. A connection of the HTTPS port takes https://
     * only. */
    assert(request("/device", HTTP_GET, "", "http://mini.local", NULL) == 200);
    assert(request("/device", HTTP_GET, "", "https://mini.local", NULL) == 200);
    assert(request("/device", HTTP_GET, "", "https://evil.example", NULL) == 403);
    httpd_req_t proxied_socket = {.handle = (void *)1, .uri = "/webrtc/signaling/client",
        .method = HTTP_GET, .origin = "https://mini.local"};
    assert(jetkvm_access_check_request(&proxied_socket, true) == ESP_OK);
    tls_connection = true;
    assert(request("/device", HTTP_GET, "", "https://mini.local", NULL) == 200);
    assert(request("/device", HTTP_GET, "", "http://mini.local", NULL) == 403);
    assert(request("/device", HTTP_GET, "", "https://evil.example", NULL) == 403);
    tls_connection = false;
    assert(!jetkvm_access_get_force_https());
    jetkvm_access_set_https_port(443);
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200);
    assert(jetkvm_access_set_force_https(true) && jetkvm_access_get_force_https());
    host_header = "[2001:db8::10]:80";
    assert(request("/device?x=1", HTTP_GET, "", NULL, NULL) == 307);
    assert(!strcmp(response_location, "https://[2001:db8::10]/device?x=1"));
    /* Use the firmware's actual URI limit, rather than a small host-only limit. */
    char long_uri[CONFIG_HTTPD_MAX_URI_LEN];
    memset(long_uri, 'a', sizeof(long_uri) - 1);
    memcpy(long_uri, "/device?x=", sizeof("/device?x=") - 1);
    long_uri[sizeof(long_uri) - 1] = '\0';
    assert(request(long_uri, HTTP_GET, "", NULL, NULL) == 307);
    assert(!strncmp(response_location, "https://[2001:db8::10]", sizeof("https://[2001:db8::10]") - 1));
    assert(!strcmp(response_location + sizeof("https://[2001:db8::10]") - 1, long_uri));
    host_header = "mini.local:80";
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 307 && response_close);
    assert(!strcmp(response_location, "https://mini.local/auth/login-local"));
    host_header = "evil.example";
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 421 && !response_location[0]);
    host_header = "mini.local";
    tls_connection = true;
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200);
    tls_connection = false;
    jetkvm_access_set_https_port(0);
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200);
    reboot_runtime(); start_access();
    assert(jetkvm_access_register((void *)1, &device) == ESP_OK);
    assert(jetkvm_access_get_force_https());
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200);
    fail_save = true;
    assert(!jetkvm_access_set_force_https(false) && jetkvm_access_get_force_https());
    fail_save = false;
    assert(jetkvm_access_set_force_https(false));
    jetkvm_access_set_https_port(443);
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200);
    jetkvm_access_set_https_port(0);
    server_ip = "192.0.2.10"; check_refusal();
    /* With a password after setup the Host is not checked: a page under
     * another name has no login cookie. A Mini without a password, and one
     * that is not set up, answer their own names only. */
    char password_cookie[192];
    memset(records, 0, sizeof(records)); reboot_runtime(); start_access();
    assert(jetkvm_access_register((void *)1, &device) == ESP_OK);
    host_header = "evil.example";
    assert(request("/device/setup", HTTP_POST, "{\"localAuthMode\":\"noPassword\"}", "http://evil.example", NULL) == 421);
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 421);
    host_header = "mini.local";
    assert(SETUP("{\"localAuthMode\":\"password\",\"password\":\"12345678\"}") == 201);
    strcpy(password_cookie, response_cookie);
    host_header = "evil.example";
    assert(request("/device", HTTP_GET, "", "http://evil.example", NULL) == 401);
    assert(jetkvm_access_admits_host(1, "evil.example"));
    assert(request("/device", HTTP_GET, "", NULL, password_cookie) == 200);
    jetkvm_access_set_https_port(443);
    assert(jetkvm_access_set_force_https(true));
    accept_header = "text/html";
    assert(request("/device", HTTP_GET, "", NULL, password_cookie) == 421 && !response_location[0]);
    assert(!strcmp(response_type, "text/html; charset=utf-8"));
    assert(strstr(response, "Force HTTPS is enabled") && !strstr(response, "evil.example"));
    accept_header = NULL;
    assert(request("/device", HTTP_GET, "", NULL, password_cookie) == 421);
    assert(!strcmp(response_type, "application/json"));
    assert(jetkvm_access_set_force_https(false));
    jetkvm_access_set_https_port(0);
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 200);
    strcpy(password_cookie, response_cookie);
    httpd_req_t foreign_socket = {.handle = (void *)1, .uri = "/webrtc/signaling/client",
        .method = HTTP_GET, .origin = "http://evil.example", .cookie = password_cookie};
    assert(jetkvm_access_check_request(&foreign_socket, true) == ESP_OK);
    host_header = "mini.local";
    /* The cookie of a login over HTTP is upstream's, with no Secure flag, and
     * both ports take it. A login over HTTPS gets a cookie of another name
     * with the flag, and only the HTTPS port takes that name. */
    assert(!strncmp(password_cookie, "authToken=", 10) && !strstr(password_cookie, "Secure"));
    assert(request("/device", HTTP_GET, "", NULL, password_cookie) == 200);
    tls_connection = true;
    assert(request("/device", HTTP_GET, "", NULL, password_cookie) == 200);
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 200);
    char secure_cookie[192]; strcpy(secure_cookie, response_cookie);
    assert(!strncmp(secure_cookie, "__Secure-authToken=", 19) && strstr(secure_cookie, "; Secure"));
    assert(strstr(secure_cookie, "HttpOnly") && strstr(secure_cookie, "SameSite=Strict"));
    assert(request("/device", HTTP_GET, "", NULL, secure_cookie) == 200);
    /* The HTTP port refuses that name, also with the token of the login. */
    tls_connection = false;
    assert(request("/device", HTTP_GET, "", NULL, secure_cookie) == 401);
    /* After the login over HTTPS, the login over HTTP stores a cookie of its
     * own name, which no Secure cookie stands in the way of. */
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 200);
    strcpy(password_cookie, response_cookie);
    assert(!strncmp(password_cookie, "authToken=", 10) && !strstr(password_cookie, "Secure"));
    /* A logout over HTTPS clears the cookie of that port. */
    tls_connection = true;
    assert(request("/auth/logout", HTTP_POST, "", NULL, password_cookie) == 200);
    assert(!strncmp(response_cookie, "__Secure-authToken=;", 20) && strstr(response_cookie, "Max-Age=0") &&
           strstr(response_cookie, "; Secure"));
    tls_connection = false;
    assert(request("/device", HTTP_GET, "", NULL, password_cookie) == 401);
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 200);
    strcpy(password_cookie, response_cookie);
    char long_cookie[4096], padding[3000];
    memset(padding, 'x', sizeof(padding) - 1); padding[sizeof(padding) - 1] = 0;
    int token_length = (int)strcspn(password_cookie, ";");
    snprintf(long_cookie, sizeof(long_cookie), "%.*s; other=%s", token_length, password_cookie, padding);
    assert(request("/device", HTTP_GET, "", NULL, long_cookie) == 200);
    snprintf(long_cookie, sizeof(long_cookie), "other=%s; %.*s", padding, token_length, password_cookie);
    assert(request("/device", HTTP_GET, "", NULL, long_cookie) == 200);
    snprintf(long_cookie, sizeof(long_cookie), "other=%s", padding);
    assert(request("/device", HTTP_GET, "", NULL, long_cookie) == 401);
    assert(request("/auth/local-password", HTTP_DELETE, "{\"password\":\"12345678\"}", NULL, password_cookie) == 200);
    check_host("evil.example", false);
    /* Other names for the Mini: valid DNS host names, compared without case
     * and trailing dot, stored across a restart. An invalid list changes
     * nothing. */
    char names[JETKVM_ACCESS_EXTRA_HOST_NAMES + 1][JETKVM_ACCESS_HOST_NAME_CAPACITY];
    const char *extra[] = {"KVM.Lab.Example.", "rack-3"};
    assert(jetkvm_access_get_extra_host_names(names, JETKVM_ACCESS_EXTRA_HOST_NAMES) == 0);
    assert(!jetkvm_access_set_extra_host_names(extra, 2));
    assert(jetkvm_access_get_extra_host_names(names, JETKVM_ACCESS_EXTRA_HOST_NAMES) == 2);
    assert(!strcmp(names[0], "kvm.lab.example") && !strcmp(names[1], "rack-3"));
    check_host("kvm.lab.example", true); check_host("KVM.LAB.EXAMPLE.:8080", true); check_host("rack-3", true);
    check_host("rack-3.local", false); check_host("lab.example", false); check_host("x.kvm.lab.example", false);
    char long_label[80], long_name[140];
    memset(long_label, 'a', 64); long_label[64] = 0;
    for (int i = 0; i < 128; ++i) long_name[i] = i % 2 ? '.' : 'a';
    long_name[127] = 'a'; long_name[128] = 0;
    const char *invalid[] = {"", ".", "bad_name", "-rack", "rack-", "a..b", "kvm.lab..", "a b", "kvm/x", "192.0.2.11",
        "kvm.local:80", long_label, long_name};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        const char *one[] = {"good", invalid[i]};
        assert(jetkvm_access_set_extra_host_names(one, 2));
    }
    const char *nine[JETKVM_ACCESS_EXTRA_HOST_NAMES + 1];
    for (size_t i = 0; i <= JETKVM_ACCESS_EXTRA_HOST_NAMES; ++i) nine[i] = "rack-3";
    assert(jetkvm_access_set_extra_host_names(nine, JETKVM_ACCESS_EXTRA_HOST_NAMES + 1));
    assert(!jetkvm_access_set_extra_host_names(nine, JETKVM_ACCESS_EXTRA_HOST_NAMES));
    assert(!jetkvm_access_set_extra_host_names(extra, 2));
    fail_save = true;
    assert(jetkvm_access_set_extra_host_names(extra, 1));
    fail_save = false;
    assert(jetkvm_access_get_extra_host_names(names, JETKVM_ACCESS_EXTRA_HOST_NAMES) == 2);
    reboot_runtime(); start_access();
    assert(jetkvm_access_register((void *)1, &device) == ESP_OK);
    assert(jetkvm_access_get_extra_host_names(names, 1) == 1 && !strcmp(names[0], "kvm.lab.example"));
    check_host("kvm.lab.example", true); check_host("rack-3", true);
    assert(!jetkvm_access_set_extra_host_names(NULL, 0));
    check_host("kvm.lab.example", false);
    reboot_runtime(); start_access();
    assert(jetkvm_access_get_extra_host_names(names, JETKVM_ACCESS_EXTRA_HOST_NAMES) == 0);
    assert(jetkvm_access_register((void *)1, &device) == ESP_OK);
    jetkvm_access_set_lease_names(lease_names);
    set_lease("Rack2", "wl.lan.", "jetkvm-mini");
    check_host("rack2", true); check_host("RACK2.wl.lan.:8080", true); check_host("jetkvm-mini.wl.lan", true);
    check_host("rack2.local", false); check_host("wl.lan", false); check_host("other.wl.lan", false);
    check_host("rack2.wl.lan.local", false); check_host("jetkvm-mini.wl.lan.local", false);
    check_host("rack2.wl", false);
    set_lease("rack2.wl.lan.", "wl.lan", "");
    check_host("rack2.wl.lan", true); check_host("rack2.wl.lan.wl.lan", false); check_host("rack2", false);
    set_lease("Rack2.", "wl.lan", "");
    check_host("rack2.wl.lan", true); check_host("rack2", true);
    set_lease("rack2", "", "jetkvm-mini");
    check_host("rack2", true); check_host("rack2.", true); check_host("jetkvm-mini.", false);
    const char *bad_hosts[] = {"*.wl.lan", "rack:80", "a..b", "-rack", "rack/other", "rack_2", "rack 2",
        "10.1.1.1"};
    for (size_t i = 0; i < sizeof(bad_hosts) / sizeof(bad_hosts[0]); ++i) {
        set_lease(bad_hosts[i], "wl.lan", "jetkvm-mini");
        check_host(bad_hosts[i], false);
        check_host("jetkvm-mini.wl.lan", true);
    }
    set_lease("10.1.1", "1", ""); check_host("10.1.1.1", false);
    set_lease("rack", "wl.lan other.example", "jetkvm-mini");
    check_host("rack", true); check_host("rack.wl.lan", false); check_host("jetkvm-mini.wl.lan", false);
    check_host("rack.wl.lan other.example", false);
    set_lease("rack", "wl..lan", ""); check_host("rack", true); check_host("rack.wl..lan", false);
    char long_host[64], long_domain[JETKVM_ACCESS_HOST_NAME_CAPACITY], joined[200];
    memset(long_host, 'h', 63); long_host[63] = 0;
    memset(long_domain, 'd', 63); long_domain[63] = 0;
    set_lease(long_host, long_domain, "");
    snprintf(joined, sizeof(joined), "%s.%s", long_host, long_domain); check_host(joined, true);
    long_domain[63] = '.'; memset(long_domain + 64, 'e', 1); long_domain[65] = 0;
    snprintf(joined, sizeof(joined), "%s.%s", long_host, long_domain); check_host(joined, false);
    check_host(long_host, true);
    for (int i = 0; i < 127; ++i) long_domain[i] = i % 2 ? '.' : 'a';
    long_domain[127] = 0;
    set_lease("rack", long_domain, "jetkvm-mini");
    snprintf(joined, sizeof(joined), "rack.%s", long_domain); check_host(joined, false);
    set_lease("rack2", "wl.lan", "jetkvm-mini");
    check_host("rack2.wl.lan", true);
    lease_bound = false;
    check_host("rack2", false); check_host("rack2.wl.lan", false); check_host("jetkvm-mini.wl.lan", false);
    check_host("mini", true);
    set_lease("rack2", "wl.lan", "");
    assert(jetkvm_access_admits_host(1, "rack2.wl.lan:80"));
    lease_bound = false;
    assert(!jetkvm_access_admits_host(1, "rack2.wl.lan:80"));
    assert(jetkvm_access_admits_host(1, "mini.local") && jetkvm_access_admits_host(1, "192.0.2.10"));
    assert(!jetkvm_access_admits_host(1, "") && !jetkvm_access_admits_host(1, NULL));
    char long_header[300];
    memset(long_header, 'a', 299); long_header[299] = 0; memcpy(long_header, "mini:", 5);
    memset(long_header + 5, '0', 294);
    assert(!jetkvm_access_admits_host(1, long_header));
    long_header[256] = 0; assert(!jetkvm_access_admits_host(1, long_header));
    long_header[255] = 0; assert(jetkvm_access_admits_host(1, long_header));
    jetkvm_access_set_lease_names(NULL);

    enum { REQUEST = 1, LAN, TAILSCALE, LAN_V6, TAILSCALE_MAPPED, OTHER_TAILNET_HOST };
    assert(jetkvm_access_register((void *)1, &device) == ESP_OK);
    jetkvm_access_set_vpn_address(tailscale_address);
    tailscale_ip = "100.101.102.103";
    socket_ips[LAN] = "192.0.2.10"; socket_ips[TAILSCALE] = "100.101.102.103";
    socket_ips[LAN_V6] = "2001:db8::10"; socket_ips[TAILSCALE_MAPPED] = "::ffff:100.101.102.103";
    socket_ips[OTHER_TAILNET_HOST] = "100.101.102.104";
    assert(jetkvm_access_get_local_access());
    for (int fd = LAN; fd <= OTHER_TAILNET_HOST; ++fd) assert(jetkvm_access_admits_socket(fd));
    assert(!jetkvm_access_socket_through_vpn(LAN) && jetkvm_access_socket_through_vpn(TAILSCALE) &&
           !jetkvm_access_socket_through_vpn(LAN_V6) &&
           jetkvm_access_socket_through_vpn(TAILSCALE_MAPPED) &&
           !jetkvm_access_socket_through_vpn(OTHER_TAILNET_HOST));
    host_header = "192.0.2.10";
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200 && !strcmp(response, "{}"));
    fail_save = true;
    assert(jetkvm_access_set_local_access(false) && jetkvm_access_get_local_access());
    fail_save = false;
    for (int fd = 0; fd < OPEN_SOCKETS; ++fd) assert(!closed_sockets[fd]);
    assert(!jetkvm_access_set_local_access(false) && !jetkvm_access_get_local_access());
    assert(closed_sockets[LAN] && closed_sockets[LAN_V6] && closed_sockets[OTHER_TAILNET_HOST] &&
           !closed_sockets[TAILSCALE] && !closed_sockets[TAILSCALE_MAPPED]);
    assert(!jetkvm_access_admits_socket(LAN) && !jetkvm_access_admits_socket(LAN_V6) &&
           !jetkvm_access_admits_socket(OTHER_TAILNET_HOST) &&
           jetkvm_access_admits_socket(TAILSCALE) && jetkvm_access_admits_socket(TAILSCALE_MAPPED));
    memset(closed_sockets, 0, sizeof(closed_sockets));
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200 && !response[0] && closed_sockets[REQUEST]);
    closed_sockets[REQUEST] = false;
    assert(request("/auth/login-local", HTTP_POST, "{\"password\":\"12345678\"}", NULL, NULL) == 200 &&
           !response[0] && last_result != ESP_OK && closed_sockets[REQUEST]);
    closed_sockets[REQUEST] = false;
    httpd_req_t local_socket = {.handle = (void *)1, .uri = "/webrtc/signaling/client",
        .method = HTTP_GET, .origin = "http://192.0.2.10"};
    assert(jetkvm_access_check_request(&local_socket, true) != ESP_OK && !response[0] &&
           closed_sockets[REQUEST]);
    memset(closed_sockets, 0, sizeof(closed_sockets));
    server_ip = "100.101.102.103"; host_header = "100.101.102.103";
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200 && !strcmp(response, "{}") &&
           !closed_sockets[REQUEST]);
    host_header = "mini.local";
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200 && !strcmp(response, "{}"));
    tailscale_ip = NULL;
    assert(!jetkvm_access_admits_socket(TAILSCALE) && !jetkvm_access_socket_through_vpn(TAILSCALE));
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200 && !response[0]);
    tailscale_ip = "100.101.102.103";
    reboot_runtime(); start_access();
    assert(jetkvm_access_register((void *)1, &device) == ESP_OK);
    assert(!jetkvm_access_get_local_access() && !jetkvm_access_admits_socket(LAN) &&
           jetkvm_access_admits_socket(TAILSCALE));
    memset(closed_sockets, 0, sizeof(closed_sockets));
    assert(!jetkvm_access_set_local_access(true) && jetkvm_access_get_local_access());
    for (int fd = 0; fd < OPEN_SOCKETS; ++fd) assert(!closed_sockets[fd]);
    server_ip = "192.0.2.10"; host_header = "192.0.2.10";
    assert(jetkvm_access_admits_socket(LAN));
    assert(request("/device", HTTP_GET, "", NULL, NULL) == 200 && !strcmp(response, "{}"));
    reboot_runtime(); start_access();
    assert(jetkvm_access_get_local_access());
    assert(!jetkvm_access_set_local_access(false));
    reboot_runtime(); start_access();
    assert(!jetkvm_access_get_local_access());
    assert(!jetkvm_factory_reset_request(NULL)); complete_reset();
    assert(jetkvm_access_get_local_access() && jetkvm_access_admits_socket(LAN));
    for (uint8_t old = 0; old < 2; ++old) {
        stored_local_disabled = !old; local_disabled_stored = true;
        stored_ts_only = old; ts_only_stored = true;
        reboot_runtime(); start_access();
        assert(jetkvm_access_get_local_access() == !old && !ts_only_stored &&
               local_disabled_stored && stored_local_disabled == old);
        reboot_runtime(); start_access();
        assert(jetkvm_access_get_local_access() == !old);
    }
    local_disabled_stored = false;
    stored_ts_only = 1; ts_only_stored = true;
    fail_save = true;
    reboot_runtime(); start_access();
    assert(!jetkvm_access_get_local_access() && ts_only_stored && !local_disabled_stored);
    fail_save = false;
    fail_erase = true;
    reboot_runtime(); start_access();
    assert(!jetkvm_access_get_local_access() && ts_only_stored);
    assert(jetkvm_access_set_local_access(true) && !jetkvm_access_get_local_access());
    fail_erase = false;
    assert(!jetkvm_access_set_local_access(true) && !ts_only_stored);
    reboot_runtime(); start_access();
    assert(jetkvm_access_get_local_access());
    assert(!jetkvm_access_set_local_access(true));
    host_header = "mini.local";
    memset(socket_ips, 0, sizeof(socket_ips));
    puts("Setup/reset integration: HTTP modes, persistence, rejection, login, legacy records, erasure and failed-phase recovery: PASS");
}
