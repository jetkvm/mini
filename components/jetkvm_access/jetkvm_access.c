#include "password_pbkdf2.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "access_contract.h"
#include "jetkvm_access.h"
#include "jetkvm_factory_reset.h"
#include "password_core.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "nvs.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "psa/crypto.h"

#define TOKEN_SECONDS (7U * 24U * 60U * 60U)
#define ROUTES_PER_SERVER 36
typedef struct { httpd_uri_t original; } guarded_route_t;
typedef struct {
    httpd_handle_t server;
    uint32_t request_epoch;
    size_t count;
    guarded_route_t routes[ROUTES_PER_SERVER];
} access_listener_t;
static EXT_RAM_BSS_ATTR access_listener_t s_listeners[2];
static SemaphoreHandle_t s_mutex;
static jetkvm_password_record_t s_password;
static char s_token[65];
static atomic_uint s_epoch;
static atomic_uint s_expiry;
static atomic_bool s_enabled;
static atomic_bool s_setup;
/* Idle timeout of the local login (upstream localAuthSessionTimeoutMinutes):
 * 0 is off. The last activity is a tick count, which is monotonic and kept
 * in RAM only, like the token. */
static atomic_uint s_idle_minutes;
static atomic_uint s_last_activity;
/* The token and the epoch that the last idle expiry ended: a request with
 * that cookie gets the session_expired code, and a signaling socket of that
 * epoch closes with code 4003. */
static char s_expired_token[65];
static atomic_uint s_expired_epoch;
typedef struct {
    char ip[INET6_ADDRSTRLEN];
    int64_t next_attempt_us, expires_us;
    unsigned failures, lockouts;
} login_limit_t;
static EXT_RAM_BSS_ATTR login_limit_t s_login_limits[32];
static bool s_password_busy;

/* Same numbers as upstream ratelimit.go so the UI's login flow sees identical behaviour. */
#define LOGIN_MAX_ATTEMPTS 5U
#define LOGIN_LOCKOUT_US (INT64_C(15) * 60 * 1000000)
/* Doublings of the 15 minute lockout: 15, 30, then 60 minutes at most. */
#define LOGIN_MAX_BACKOFF 2U
static void (*s_revoke_local)(void);
static size_t (*s_host_names)(char (*names)[JETKVM_ACCESS_HOST_NAME_CAPACITY], size_t capacity);
static bool (*s_lease_names)(char host[JETKVM_ACCESS_HOST_NAME_CAPACITY],
                             char domain[JETKVM_ACCESS_HOST_NAME_CAPACITY],
                             char hostname[JETKVM_ACCESS_HOST_NAME_CAPACITY]);
static EXT_RAM_BSS_ATTR char s_extra_names[JETKVM_ACCESS_EXTRA_HOST_NAMES][JETKVM_ACCESS_HOST_NAME_CAPACITY];
static size_t s_extra_count;
static atomic_bool s_local_access_off;
static atomic_bool s_force_https;
static atomic_uint s_https_port;
static bool (*s_vpn_address)(uint8_t ipv4[4]);

/* Use the socket peer, never a caller-supplied forwarding header. Keep active
 * lockouts when the bounded table fills; reclaim only idle entries. */
static login_limit_t *login_limit(httpd_req_t *req)
{
    struct sockaddr_storage peer;
    socklen_t size = sizeof(peer);
    char ip[INET6_ADDRSTRLEN];
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&peer, &size) != 0)
        return NULL;
    const void *address = peer.ss_family == AF_INET ?
        (const void *)&((struct sockaddr_in *)&peer)->sin_addr :
        (const void *)&((struct sockaddr_in6 *)&peer)->sin6_addr;
    int family = peer.ss_family;
    if (family == AF_INET6 && IN6_IS_ADDR_V4MAPPED((const struct in6_addr *)address)) {
        address = (const unsigned char *)address + 12;
        family = AF_INET;
    }
    if (!inet_ntop(family, address, ip, sizeof(ip))) return NULL;
    int64_t now = esp_timer_get_time();
    login_limit_t *available = NULL;
    for (size_t i = 0; i < sizeof(s_login_limits) / sizeof(s_login_limits[0]); ++i) {
        login_limit_t *entry = &s_login_limits[i];
        if (entry->expires_us <= now) memset(entry, 0, sizeof(*entry));
        if (strcmp(entry->ip, ip) == 0) return entry;
        if (!entry->ip[0]) available = entry;
    }
    if (available) {
        snprintf(available->ip, sizeof(available->ip), "%s", ip);
        available->expires_us = now + (LOGIN_LOCKOUT_US << LOGIN_MAX_BACKOFF);
    }
    return available;
}

static void wipe(void *p, size_t n)
{
    volatile uint8_t *b = p;
    while (n--) *b++ = 0;
}
typedef struct {
    const char *password;
    const uint8_t *salt;
    uint32_t cost;
    uint8_t *hash;
    SemaphoreHandle_t done;
    bool result;
} derivation_t;
static void derivation_yield(void) { vTaskDelay(1); }
static void derive_worker(void *argument)
{
    derivation_t *job = argument;
    job->result = jetkvm_password_pbkdf2(job->password, job->salt, job->cost, job->hash, derivation_yield);
    xSemaphoreGive(job->done);
    vTaskDeleteWithCaps(NULL);
}
static bool derive(const char *password, const uint8_t salt[16], uint32_t cost,
                   uint8_t hash[32], void *ctx)
{
    (void)ctx;
    StaticSemaphore_t storage;
    derivation_t job = {.password=password, .salt=salt, .cost=cost, .hash=hash,
        .done=xSemaphoreCreateBinaryStatic(&storage)};
    /* This task never writes flash, so its small working stack can use normal
     * internal SRAM. The HTTP task retains its cache-safe stack for NVS. */
    bool created = xTaskCreateWithCaps(derive_worker, "password", 4096, &job, 1, NULL,
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == pdPASS;
    if (created) xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    return created && job.result;
}
static bool random_bytes(uint8_t *bytes, size_t size, void *ctx)
{
    (void)ctx;
    esp_fill_random(bytes, size);
    return true;
}
static bool save_password(const jetkvm_password_record_t *record, void *ctx)
{
    (void)ctx;
    nvs_handle_t handle;
    if (nvs_open("jk_access", NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t err = nvs_set_blob(handle, "password", record, sizeof(*record));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err == ESP_OK;
}
static bool stage_password(const jetkvm_password_record_t *record, void *ctx)
{
    (void)record; (void)ctx;
    return true; /* Publication and NVS commit happen after the epoch check. */
}
static const jetkvm_password_backend_t s_backend = {
    .derive = derive, .random = random_bytes, .save = stage_password,
};
bool jetkvm_access_password_enabled(void) { return atomic_load(&s_enabled); }
bool jetkvm_access_is_setup(void) { return atomic_load(&s_setup); }
static void (*s_setup_listener)(void);
void jetkvm_access_set_setup_listener(void (*listener)(void)) { s_setup_listener = listener; }
/* A session (signaling socket, peer, queued control) stays valid for the
 * epoch it was admitted under. Upstream keeps a connected page working after
 * its cookie is cleared or expires; only a password change, setup or login
 * (a new epoch) revokes it. Cookie admission also needs a fresh token. */
bool jetkvm_access_epoch_valid(uint32_t epoch)
{
    return epoch && epoch == atomic_load(&s_epoch);
}
static bool token_fresh(void)
{
    return !atomic_load(&s_enabled) ||
        (int32_t)(atomic_load(&s_expiry) - xTaskGetTickCount()) > 0;
}
bool jetkvm_access_lock_epoch(uint32_t epoch)
{
    if (!s_mutex || xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY) != pdTRUE) return false;
    if (jetkvm_access_epoch_valid(epoch)) return true;
    xSemaphoreGiveRecursive(s_mutex);
    return false;
}
void jetkvm_access_unlock(void) { xSemaphoreGiveRecursive(s_mutex); }

static access_listener_t *listener(httpd_handle_t server)
{
    for (size_t i = 0; i < 2; ++i) if (s_listeners[i].server == server) return &s_listeners[i];
    return NULL;
}
uint32_t jetkvm_access_request_epoch(httpd_req_t *req)
{
    access_listener_t *owner = listener(req->handle);
    return owner ? owner->request_epoch : 0;
}
/* JSON API responses keep their connection like upstream's Go server: the
 * UI's route loader then re-uses a warm socket and its 401 redirect lands
 * before a rejected WebSocket upgrade makes the page reload itself. A
 * rejection with an unread body still closes, which drains that body. The
 * close header and the handler result must agree: HTTPD closes only on a
 * failed handler, and a client that saw no close header would reuse the
 * socket and get a reset instead of its next reply. */
static bool rejection_closes(httpd_req_t *req)
{
    /* An unread body would poison the next request on the connection, and a
     * refused WebSocket upgrade ends the connection: the pre-handshake hook
     * can only fail the upgrade, after which HTTPD closes the socket. */
    return req->content_len > 0 || httpd_req_get_hdr_value_len(req, "Upgrade") > 0;
}
esp_err_t jetkvm_access_rejection_result(httpd_req_t *req)
{
    return rejection_closes(req) ? ESP_FAIL : ESP_OK;
}
static esp_err_t json_error_code(httpd_req_t *req, const char *status, const char *message,
                                 const char *code)
{
    httpd_resp_set_status(req, status);
    if (rejection_closes(req)) httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_set_type(req, "application/json");
    /* no-cache, not no-store: Chromium only drains an unread fetch body into
     * its cache, and the shared UI never reads the /device 401 body it
     * redirects on.  With no-store that fetch stays in flight and pages
     * waiting for network idle never settle.  Upstream sends no directive. */
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    char body[160];
    if (code) snprintf(body, sizeof(body), "{\"error\":\"%s\",\"code\":\"%s\"}", message, code);
    else snprintf(body, sizeof(body), "{\"error\":\"%s\"}", message);
    (void)httpd_resp_sendstr(req, body);
    return jetkvm_access_rejection_result(req);
}
static esp_err_t json_error(httpd_req_t *req, const char *status, const char *message)
{
    return json_error_code(req, status, message, NULL);
}
void jetkvm_access_set_host_names(size_t (*names)(char (*names)[JETKVM_ACCESS_HOST_NAME_CAPACITY],
                                                  size_t capacity))
{
    s_host_names = names;
}
void jetkvm_access_set_lease_names(bool (*lease)(char host[JETKVM_ACCESS_HOST_NAME_CAPACITY],
                                                 char domain[JETKVM_ACCESS_HOST_NAME_CAPACITY],
                                                 char hostname[JETKVM_ACCESS_HOST_NAME_CAPACITY]))
{
    s_lease_names = lease;
}
static bool is_local_address(int fd, int family, const uint8_t *address)
{
    struct sockaddr_storage local;
    socklen_t size = sizeof(local);
    if (getsockname(fd, (struct sockaddr *)&local, &size) != 0) return false;
    const uint8_t *own = local.ss_family == AF_INET ?
        (const uint8_t *)&((struct sockaddr_in *)&local)->sin_addr :
        (const uint8_t *)&((struct sockaddr_in6 *)&local)->sin6_addr;
    int own_family = local.ss_family;
    if (own_family == AF_INET6 && IN6_IS_ADDR_V4MAPPED((const struct in6_addr *)own)) {
        own += 12;
        own_family = AF_INET;
    }
    return own_family == family && memcmp(own, address, family == AF_INET ? 4 : 16) == 0;
}
void jetkvm_access_set_vpn_address(bool (*address)(uint8_t ipv4[4]))
{
    s_vpn_address = address;
}
bool jetkvm_access_socket_through_vpn(int fd)
{
    struct sockaddr_storage local;
    socklen_t size = sizeof(local);
    if (getsockname(fd, (struct sockaddr *)&local, &size) != 0) return false;
    const uint8_t *own = NULL;
    if (local.ss_family == AF_INET) {
        own = (const uint8_t *)&((struct sockaddr_in *)&local)->sin_addr;
    } else if (local.ss_family == AF_INET6 &&
               IN6_IS_ADDR_V4MAPPED(&((struct sockaddr_in6 *)&local)->sin6_addr)) {
        own = (const uint8_t *)&((struct sockaddr_in6 *)&local)->sin6_addr + 12;
    }
    uint8_t vpn[4];
    bool known = s_vpn_address && s_vpn_address(vpn);
    return jetkvm_access_arrived_through_vpn(own, known ? vpn : NULL);
}
bool jetkvm_access_admits_socket(int fd)
{
    return !atomic_load(&s_local_access_off) || jetkvm_access_socket_through_vpn(fd);
}
bool jetkvm_access_get_local_access(void) { return !atomic_load(&s_local_access_off); }
/* HTTPD's open sockets per listener (configure_http() in webrtc_http.c sets
 * 8); a listener with more is left to the Host check. */
#define OPEN_SOCKETS_PER_SERVER 16
/* Runs on the listener's HTTPD task, so no connection opens or closes
 * meanwhile and each number names the connection that was read. shutdown()
 * and not httpd_sess_trigger_close(): that one queues a session slot, which
 * another connection can take before the queued close runs. HTTPD then
 * reads the end of the connection and frees its session. */
static void close_unadmitted(void *arg)
{
    httpd_handle_t server = arg;
    int sockets[OPEN_SOCKETS_PER_SERVER];
    size_t count = OPEN_SOCKETS_PER_SERVER;
    if (httpd_get_client_list(server, &count, sockets) != ESP_OK) return;
    for (size_t i = 0; i < count; ++i) {
        if (!jetkvm_access_admits_socket(sockets[i])) (void)shutdown(sockets[i], SHUT_RDWR);
    }
}
const char *jetkvm_access_set_local_access(bool enabled)
{
    if (!s_mutex) return "Access control unavailable";
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    nvs_handle_t handle;
    esp_err_t err = nvs_open("jk_access", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, "local_disabled", enabled ? 0 : 1);
        if (err == ESP_OK) err = nvs_erase_key(handle, "ts_only");
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err == ESP_OK) atomic_store(&s_local_access_off, !enabled);
    jetkvm_access_unlock();
    if (err != ESP_OK) return "The setting could not be stored";
    /* The quick way only: a connection that stays open for any reason gets
     * no answer from the Host check, and the signaling socket checks its own
     * connection again with each frame and each poll. */
    for (size_t i = 0; !enabled && i < 2; ++i) {
        httpd_handle_t server = s_listeners[i].server;
        if (server) (void)httpd_queue_work(server, close_unadmitted, server);
    }
    return NULL;
}
/* A DNS-rebinding page reaches the device under the attacker's name, which
 * the browser sends as Host and as Origin. Answer only the address the client
 * connected to and the device's own names, with or without an Origin. */
/* A DNS host name of dot-separated labels of letters, digits and hyphens,
 * in lower case and without a trailing dot. An IPv4 address is not one. */
static bool normalize_host_name(const char *name, char normalized[JETKVM_ACCESS_HOST_NAME_CAPACITY])
{
    size_t length = name ? strlen(name) : 0;
    if (length && name[length - 1] == '.') --length;
    if (!length || length >= JETKVM_ACCESS_HOST_NAME_CAPACITY) return false;
    size_t label = 0;
    for (size_t i = 0; i < length; ++i) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        bool end = i + 1 == length || name[i + 1] == '.';
        if (c == '.') {
            label = 0;
        } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c == '-' && label && !end)) {
            if (++label > 63) return false;
        } else {
            return false;
        }
        if (c == '.' && (i == 0 || name[i - 1] == '.')) return false;
        normalized[i] = c;
    }
    normalized[length] = '\0';
    if (normalized[length - 1] == '.') return false;
    struct in_addr ipv4;
    return inet_pton(AF_INET, normalized, &ipv4) != 1;
}
size_t jetkvm_access_get_extra_host_names(char (*names)[JETKVM_ACCESS_HOST_NAME_CAPACITY], size_t capacity)
{
    if (!s_mutex) return 0;
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    size_t count = s_extra_count < capacity ? s_extra_count : capacity;
    memcpy(names, s_extra_names, count * sizeof(s_extra_names[0]));
    jetkvm_access_unlock();
    return count;
}
const char *jetkvm_access_set_extra_host_names(const char *const *names, size_t count)
{
    /* Static, as the caller's stack may be small; the mutex orders setters. */
    static EXT_RAM_BSS_ATTR char staged[JETKVM_ACCESS_EXTRA_HOST_NAMES][JETKVM_ACCESS_HOST_NAME_CAPACITY];
    static EXT_RAM_BSS_ATTR char stored[sizeof(staged)];
    if (count > JETKVM_ACCESS_EXTRA_HOST_NAMES) return "At most 8 other names";
    if (!s_mutex) return "Access control unavailable";
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    stored[0] = '\0';
    for (size_t i = 0; i < count; ++i) {
        if (!normalize_host_name(names[i], staged[i])) {
            jetkvm_access_unlock();
            return "A name has letters, digits and hyphens in dot-separated labels of at most 63 characters, "
                   "at most 127 characters in all, and is not an IP address";
        }
        if (i) strcat(stored, "\n");
        strcat(stored, staged[i]);
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open("jk_access", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_str(handle, "host_names", stored);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err == ESP_OK) {
        memcpy(s_extra_names, staged, count * sizeof(staged[0]));
        s_extra_count = count;
    }
    jetkvm_access_unlock();
    return err == ESP_OK ? NULL : "The names could not be stored";
}
static bool extra_host_name(const char *name)
{
    if (!s_mutex) return false;
    bool match = false;
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    for (size_t i = 0; i < s_extra_count; ++i) match |= strcasecmp(name, s_extra_names[i]) == 0;
    jetkvm_access_unlock();
    return match;
}
static void load_extra_host_names(nvs_handle_t handle)
{
    static EXT_RAM_BSS_ATTR char stored[JETKVM_ACCESS_EXTRA_HOST_NAMES * JETKVM_ACCESS_HOST_NAME_CAPACITY];
    size_t size = sizeof(stored);
    s_extra_count = 0;
    if (nvs_get_str(handle, "host_names", stored, &size) != ESP_OK) return;
    for (char *line = stored, *next; line && s_extra_count < JETKVM_ACCESS_EXTRA_HOST_NAMES; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        if (normalize_host_name(line, s_extra_names[s_extra_count])) ++s_extra_count;
    }
}
static bool lease_name_is(const char *requested, const char *name, const char *domain)
{
    char joined[2 * JETKVM_ACCESS_HOST_NAME_CAPACITY], normalized[JETKVM_ACCESS_HOST_NAME_CAPACITY];
    if (!name[0] || (domain && !domain[0])) return false;
    if (domain) snprintf(joined, sizeof(joined), "%s.%s", name, domain);
    else snprintf(joined, sizeof(joined), "%s", name);
    return normalize_host_name(joined, normalized) && strcasecmp(requested, normalized) == 0;
}
static bool lease_host_name(const char *requested)
{
    char host[JETKVM_ACCESS_HOST_NAME_CAPACITY], domain[JETKVM_ACCESS_HOST_NAME_CAPACITY];
    char hostname[JETKVM_ACCESS_HOST_NAME_CAPACITY], normalized[JETKVM_ACCESS_HOST_NAME_CAPACITY];
    if (!s_lease_names || !s_lease_names(host, domain, hostname)) return false;
    const bool short_host = normalize_host_name(host, normalized) && !strchr(normalized, '.');
    return lease_name_is(requested, host, NULL) || (short_host && lease_name_is(requested, normalized, domain)) ||
        lease_name_is(requested, hostname, domain);
}
static bool host_allowed(int fd, char *host)
{
    char *name = host, *rest;
    if (*name == '[') {
        rest = strchr(++name, ']');
        if (!rest) return false;
        *rest++ = '\0';
    } else {
        rest = name + strcspn(name, ":");
    }
    if (*rest == ':') {
        *rest++ = '\0';
        if (!*rest || rest[strspn(rest, "0123456789")]) return false;
    } else if (*rest) {
        return false;
    }
    uint8_t address[16];
    if (host[0] == '[') {
        static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (inet_pton(AF_INET6, name, address) != 1) return false;
        if (memcmp(address, mapped, sizeof(mapped)) != 0) return is_local_address(fd, AF_INET6, address);
        memmove(address, address + sizeof(mapped), 4);
        return is_local_address(fd, AF_INET, address);
    }
    if (inet_pton(AF_INET, name, address) == 1) return is_local_address(fd, AF_INET, address);
    size_t length = strlen(name);
    if (length && name[length - 1] == '.') name[--length] = '\0';
    if (!length) return false;
    char names[5][JETKVM_ACCESS_HOST_NAME_CAPACITY];
    size_t count = s_host_names ? s_host_names(names, sizeof(names) / sizeof(names[0])) : 0;
    if (extra_host_name(name)) return true;
    for (size_t i = 0; i < count; ++i) {
        size_t own = strlen(names[i]);
        if (own && names[i][own - 1] == '.') --own;
        if (own && strncasecmp(name, names[i], own) == 0 &&
            (!name[own] || strcasecmp(name + own, ".local") == 0)) return true;
    }
    return lease_host_name(name);
}
/* What a refused Host gets. A page under a foreign name can read it, and the
 * Host is the sender's text, so both texts are constants: no address, no name
 * of the device, no version and nothing from the request. The IP address is
 * on the screen of the device, which only a person at the device sees. */
static const char HOST_REFUSAL_PAGE[] =
    "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>This KVM does not answer to this name</title></head><body>"
    "<h1>This KVM does not answer to this name</h1>"
    "<p>This JetKVM has no password. A malicious website could point its own name at your JetKVM "
    "and use your browser to control it. To prevent this, JetKVM rejects requests for names it "
    "does not recognize.</p>"
    "<p>To use this name:</p>"
    "<ol><li>Open the KVM by its IP address. The screen of the KVM shows the IP address. "
    "If the first setup starts, complete it.</li>"
    "<li>Go to Settings &gt; Access &gt; Other Names for This KVM.</li>"
    "<li>Add the name, and save.</li></ol>"
    "<p>Or set a password in Settings &gt; Access. With a password, each name works.</p>"
    "</body></html>";
static const char HOST_REFUSAL_JSON[] =
    "{\"error\":\"Unknown host\",\"hint\":\"Open the KVM by its IP address and add this name in "
    "Settings > Access > Other Names for This KVM, or set a password. "
    "The screen of the KVM shows the IP address.\"}";
/* A browser that opens a page names text/html in Accept; a script, a fetch
 * and a file of the UI do not. */
static bool page_request(httpd_req_t *req)
{
    if (req->method != HTTP_GET && req->method != HTTP_HEAD) return false;
    /* A value that does not fit counts as no page request. */
    char accept[256] = "";
    if (httpd_req_get_hdr_value_str(req, "Accept", accept, sizeof(accept)) != ESP_OK) return false;
    for (const char *type = accept; *type; ++type)
        if (strncasecmp(type, "text/html", 9) == 0) return true;
    return false;
}
static void host_refusal_response(httpd_req_t *req, const char *html, const char *json)
{
    bool page = page_request(req);
    httpd_resp_set_status(req, "421 Misdirected Request");
    if (rejection_closes(req)) httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_set_type(req, page ? "text/html; charset=utf-8" : "application/json");
    /* no-cache as in json_error_code(). */
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    (void)httpd_resp_sendstr(req, page ? html : json);
}
static void host_refusal(httpd_req_t *req)
{
    host_refusal_response(req, HOST_REFUSAL_PAGE, HOST_REFUSAL_JSON);
}
static const char HTTPS_HOST_REFUSAL_PAGE[] =
    "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Use a recognized name for HTTPS</title></head><body>"
    "<h1>Use a recognized name for HTTPS</h1>"
    "<p>Force HTTPS is enabled. To avoid redirecting to an unrecognized name, "
    "open the KVM by the IP address shown on its screen.</p>"
    "<p>To use another name, add it in Settings &gt; Access &gt; Other Names for This KVM.</p>"
    "</body></html>";
static bool secure_connection(httpd_req_t *req);

bool jetkvm_access_get_force_https(void)
{
    return atomic_load(&s_force_https);
}

bool jetkvm_access_set_force_https(bool enabled)
{
    if (!s_mutex) return false;
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    nvs_handle_t handle;
    esp_err_t err = nvs_open("jk_access", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, "force_https", enabled ? 1 : 0);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err == ESP_OK) atomic_store(&s_force_https, enabled);
    jetkvm_access_unlock();
    return err == ESP_OK;
}

void jetkvm_access_set_https_port(uint16_t port)
{
    atomic_store(&s_https_port, port);
}

static void redirect_https(httpd_req_t *req, uint16_t port)
{
    char host[256], checked[256];
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        (void)json_error(req, "400 Bad Request", "Host required");
        return;
    }
    strcpy(checked, host);
    if (!host_allowed(httpd_req_to_sockfd(req), checked)) {
        host_refusal_response(req, HTTPS_HOST_REFUSAL_PAGE,
            "{\"error\":\"Use a recognized device name or address for HTTPS\"}");
        return;
    }
    char *end = host[0] == '[' ? strchr(host, ']') : host + strcspn(host, ":");
    if (!end) { (void)json_error(req, "400 Bad Request", "Invalid redirect target"); return; }
    if (host[0] == '[') ++end;
    *end = '\0';
    if (!host[0] || strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]") != strlen(host) ||
        req->uri[0] != '/' || strpbrk(req->uri, "\r\n\\") != NULL) {
        (void)json_error(req, "400 Bad Request", "Invalid redirect target");
        return;
    }
    char authority[264];
    if (port == 443) snprintf(authority, sizeof(authority), "%s", host);
    else snprintf(authority, sizeof(authority), "%s:%u", host, (unsigned)port);
    /* The configured URI limit alone can exceed the HTTP task stack.
     * Allocate only the actual redirect length and keep it alive through send. */
    int length = snprintf(NULL, 0, "https://%s%s", authority, req->uri);
    if (length < 0 || (size_t)length >= sizeof(authority) + CONFIG_HTTPD_MAX_URI_LEN + 10) {
        (void)json_error(req, "414 URI Too Long", "Invalid redirect target");
        return;
    }
    size_t size = (size_t)length + 1;
    char *location = malloc(size);
    if (!location) {
        (void)json_error(req, "500 Internal Server Error", "Redirect allocation failed");
        return;
    }
    snprintf(location, size, "https://%s%s", authority, req->uri);
    httpd_resp_set_status(req, "307 Temporary Redirect");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (rejection_closes(req)) httpd_resp_set_hdr(req, "Connection", "close");
    (void)httpd_resp_sendstr(req, "");
    free(location);
}

esp_err_t jetkvm_access_check_host(httpd_req_t *req)
{
    /* A connection that local network access off does not admit gets no
     * answer and is closed. The web server refuses such a connection when it
     * opens; this covers one that was open before the setting turned off, and
     * a listener whose open hook cannot refuse.
     * Already on the HTTPD task: shut the socket down now, and HTTPD reads
     * the end of the connection and frees its session. */
    if (!jetkvm_access_admits_socket(httpd_req_to_sockfd(req))) {
        (void)shutdown(httpd_req_to_sockfd(req), SHUT_RDWR);
        return ESP_ERR_INVALID_STATE;
    }
    uint16_t port = atomic_load(&s_https_port);
    if (port && atomic_load(&s_force_https) && !secure_connection(req)) {
        redirect_https(req, port);
        return ESP_ERR_INVALID_STATE;
    }
    /* With a password after setup, a page under another name has no login
     * cookie and gets 401, so only the setup and a Mini without a password
     * need the Host check. */
    char host[256];
    if ((atomic_load(&s_setup) && atomic_load(&s_enabled)) ||
        (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) == ESP_OK &&
         host_allowed(httpd_req_to_sockfd(req), host))) return ESP_OK;
    host_refusal(req);
    return ESP_ERR_INVALID_STATE;
}
bool jetkvm_access_admits_host(int fd, const char *value)
{
    char host[256];
    if (atomic_load(&s_setup) && atomic_load(&s_enabled)) return true;
    if (!value || strlen(value) >= sizeof(host)) return false;
    strcpy(host, value);
    return host_allowed(fd, host);
}
/* One server has both ports. Only a connection of the HTTPS port has a
 * transport context: its TLS session. */
static bool secure_connection(httpd_req_t *req)
{
    return httpd_sess_get_transport_ctx(req->handle, httpd_req_to_sockfd(req)) != NULL;
}
static bool origin_allowed(httpd_req_t *req, bool required)
{
    access_listener_t *owner = listener(req->handle);
    if (!owner) return false;
    if (!httpd_req_get_hdr_value_len(req, "Origin")) return !required;
    char host[256], origin[272], expected[272];
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK ||
        httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK) return false;
    snprintf(expected, sizeof(expected), "https://%s", host);
    if (strcmp(origin, expected) == 0) return true;
    snprintf(expected, sizeof(expected), "http://%s", host);
    return !secure_connection(req) && strcmp(origin, expected) == 0;
}
/* A login over HTTPS gets its token in a cookie of another name, with the
 * Secure flag, which a browser sends over HTTPS only. Upstream has one
 * cookie without the flag for both. One name with the flag would not do: a
 * browser lets no HTTP answer replace a Secure cookie, so after a login
 * over HTTPS the HTTP login could not store its token. A login over HTTP
 * keeps upstream's cookie, which the HTTPS port takes too. */
#define COOKIE_NAME "authToken="
#define SECURE_COOKIE_NAME "__Secure-authToken="
static const char *cookie_name(httpd_req_t *req) { return secure_connection(req) ? SECURE_COOKIE_NAME : COOKIE_NAME; }
static const char *cookie_flags(httpd_req_t *req)
{
    return secure_connection(req) ? "HttpOnly; SameSite=Strict; Secure" : "HttpOnly; SameSite=Strict";
}
static bool cookie_has(httpd_req_t *req, const char *token)
{
    size_t size = httpd_req_get_hdr_value_len(req, "Cookie") + 1;
    if (!token[0] || size == 1) return false;
    char *cookie = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!cookie) return false;
    if (httpd_req_get_hdr_value_str(req, "Cookie", cookie, size) != ESP_OK) {
        heap_caps_free(cookie);
        return false;
    }
    /* A client can send the Secure cookie's name over HTTP by hand; only the
     * HTTPS port takes it. */
    const size_t secure_name = secure_connection(req) ? strlen(SECURE_COOKIE_NAME) : 0;
    bool match = false;
    char *part = cookie;
    while (part && *part) {
        while (*part == ' ' || *part == ';') ++part;
        char *end = strchr(part, ';');
        size_t length = end ? (size_t)(end - part) : strlen(part);
        if (length == 10 + 64 && memcmp(part, COOKIE_NAME, 10) == 0 &&
            jetkvm_password_equal(part + 10, token, 64)) match = true;
        if (secure_name && length == secure_name + 64 && memcmp(part, SECURE_COOKIE_NAME, secure_name) == 0 &&
            jetkvm_password_equal(part + secure_name, token, 64)) match = true;
        part = end ? end + 1 : NULL;
    }
    wipe(cookie, size);
    heap_caps_free(cookie);
    return match;
}
static bool cookie_matches(httpd_req_t *req) { return cookie_has(req, s_token); }
static void rotate_token(bool issue);
static uint32_t idle_timeout_ticks(void)
{
    return jetkvm_access_lifetime_ticks(atomic_load(&s_idle_minutes) * 60U, configTICK_RATE_HZ);
}
/* Upstream counts protected HTTP requests, input and state-changing RPC calls
 * as activity; the signaling paths only keep a connection alive. */
static bool signaling_path(const httpd_req_t *req);
void jetkvm_access_note_activity(void)
{
    atomic_store(&s_last_activity, xTaskGetTickCount());
}
/* A password and a timeout, and no activity for the timeout. Lock-free, so a
 * caller can poll it; expire_idle_locked() decides, and needs a token. The
 * token's own lifetime does not count: a session that input kept past it
 * still expires when it goes idle. */
static bool login_idle(void)
{
    uint32_t timeout = idle_timeout_ticks();
    /* The activity first: a store between the two reads then only makes the
     * difference smaller, where the other order would wrap it. */
    uint32_t last = atomic_load(&s_last_activity);
    uint32_t now = xTaskGetTickCount();
    return timeout && atomic_load(&s_enabled) && now - last >= timeout;
}
static bool expire_idle_locked(void)
{
    if (!login_idle() || !s_token[0]) return false;
    memcpy(s_expired_token, s_token, sizeof(s_expired_token));
    atomic_store(&s_expired_epoch, atomic_load(&s_epoch));
    /* A new epoch ends the local session of the login: its signaling socket,
     * peer, queued input and uploads, as a password change does. */
    rotate_token(false);
    ESP_LOGI("jetkvm_access", "local login expired after inactivity");
    return true;
}
bool jetkvm_access_expire_idle(void)
{
    if (!s_mutex || !login_idle()) return false;
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    bool expired = expire_idle_locked();
    jetkvm_access_unlock();
    return expired;
}
bool jetkvm_access_epoch_expired(uint32_t epoch)
{
    return epoch && epoch == atomic_load(&s_expired_epoch);
}
unsigned jetkvm_access_get_idle_minutes(void) { return atomic_load(&s_idle_minutes); }
const char *jetkvm_access_set_idle_minutes(unsigned minutes)
{
    if (minutes > JETKVM_ACCESS_MAX_IDLE_MINUTES) return "session timeout must be between 0 and 1440 minutes";
    if (!s_mutex) return "Access control unavailable";
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    nvs_handle_t handle;
    esp_err_t err = nvs_open("jk_access", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u16(handle, "idle_minutes", (uint16_t)minutes);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err == ESP_OK) {
        /* A changed timeout counts from the change. */
        jetkvm_access_note_activity();
        atomic_store(&s_idle_minutes, minutes);
    }
    jetkvm_access_unlock();
    return err == ESP_OK ? NULL : "The session timeout could not be stored";
}
esp_err_t jetkvm_access_check_request(httpd_req_t *req, bool require_origin)
{
    access_listener_t *owner = listener(req->handle);
    if (!owner || !s_mutex) return ESP_FAIL;
    owner->request_epoch = 0;
    if (jetkvm_access_check_host(req) != ESP_OK) return ESP_ERR_INVALID_STATE;
    if (!origin_allowed(req, require_origin)) {
        (void)json_error(req, "403 Forbidden", "Device UI origin required");
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    (void)expire_idle_locked();
    uint32_t epoch = atomic_load(&s_epoch);
    bool setup = atomic_load(&s_setup);
    bool allowed = setup && jetkvm_access_epoch_valid(epoch) &&
                   (!s_password.enabled || (token_fresh() && cookie_matches(req)));
    bool expired = !allowed && setup && s_password.enabled && cookie_has(req, s_expired_token);
    if (allowed) {
        owner->request_epoch = epoch;
        if (!signaling_path(req)) jetkvm_access_note_activity();
    }
    jetkvm_access_unlock();
    if (allowed) return ESP_OK;
    if (expired) {
        /* No Set-Cookie that clears the expired cookie: a browser applies it
         * from a refused WebSocket upgrade, whose body the page cannot read,
         * and every later request would then lose the reason. */
        (void)json_error_code(req, "401 Unauthorized", "Session expired", "session_expired");
    } else {
        (void)json_error(req, "401 Unauthorized", setup ? "Authentication required" : "Setup required");
    }
    return ESP_ERR_INVALID_STATE;
}
static void rotate_token(bool issue)
{
    /* Called under the authority mutex; admission and mutations cannot cross
     * this boundary. Invalidate queued local control before issuing a token. */
    unsigned epoch = atomic_fetch_add(&s_epoch, 1) + 1;
    if (!epoch) atomic_fetch_add(&s_epoch, 1);
    atomic_store(&s_expiry, xTaskGetTickCount());
    wipe(s_token, sizeof(s_token));
    if (s_revoke_local) s_revoke_local();
    if (issue) {
        uint8_t bytes[32];
        esp_fill_random(bytes, sizeof(bytes));
        for (size_t i = 0; i < sizeof(bytes); ++i) snprintf(s_token + 2*i, 3, "%02x", bytes[i]);
        wipe(bytes, sizeof(bytes));
        atomic_store(&s_expiry, xTaskGetTickCount() + jetkvm_access_lifetime_ticks(TOKEN_SECONDS, configTICK_RATE_HZ));
        jetkvm_access_note_activity();
    }
    atomic_store(&s_enabled, s_password.enabled != 0);
}
/* Logout forgets the cookie token so the next page load must log in again,
 * but it does not start a new epoch: the page that logged out keeps its
 * live session until it navigates, as upstream JetKVM does. Revoking here
 * would close the signaling socket; the UI would then probe /device, get 401,
 * and reload itself during its own navigation. */
static void clear_token(void)
{
    atomic_store(&s_expiry, xTaskGetTickCount());
    wipe(s_token, sizeof(s_token));
    atomic_store(&s_enabled, s_password.enabled != 0);
}
static bool request_path_is(const httpd_req_t *req, const char *path)
{
    /* HTTPD matches the path without its query string; auth decisions must
     * use that same path even though req->uri includes the query. */
    size_t length = strlen(path);
    return strncmp(req->uri, path, length) == 0 &&
        (req->uri[length] == '\0' || req->uri[length] == '?');
}
static bool signaling_path(const httpd_req_t *req)
{
    /* The WebSocket, and the event poll and signal post of the diagnostic
     * HTTP transport. */
    return request_path_is(req, "/webrtc/signaling/client") ||
        request_path_is(req, "/webrtc/events") || request_path_is(req, "/webrtc/signal");
}
static esp_err_t auth_handler(httpd_req_t *req)
{
    if (!origin_allowed(req, false)) return json_error(req, "403 Forbidden", "Device UI origin required");
    char body[1024] = {0};
    cJSON *json = NULL;
    bool logout = request_path_is(req, "/auth/logout");
    if (!logout) {
        if (req->content_len == 0 || req->content_len >= sizeof(body)) return json_error(req, "400 Bad Request", "Invalid password request");
        size_t received = 0;
        int64_t deadline = esp_timer_get_time() + 10000000;
        while (received < req->content_len) {
            if (esp_timer_get_time() >= deadline) { wipe(body, sizeof(body)); return json_error(req, "408 Request Timeout", "Incomplete request"); }
            int count = httpd_req_recv(req, body + received, req->content_len - received);
            if (count <= 0) { wipe(body, sizeof(body)); return json_error(req, "400 Bad Request", "Incomplete request"); }
            received += count;
        }
        /* cJSON represents strings as C strings. Reject encoded NULs before
         * decoding so credentials cannot be silently truncated. */
        if (!memchr(body, 0, received) && !jetkvm_access_has_encoded_nul(body)) {
            const char *end = NULL;
            json = cJSON_ParseWithLengthOpts(body, received + 1, &end, true);
        }
        wipe(body, sizeof(body));
        if (!cJSON_IsObject(json)) { cJSON_Delete(json); return json_error(req, "400 Bad Request", "Invalid JSON"); }
    }
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(json, "password");
    const cJSON *old = cJSON_GetObjectItemCaseSensitive(json, "oldPassword");
    const cJSON *next = cJSON_GetObjectItemCaseSensitive(json, "newPassword");
    bool login = request_path_is(req, "/auth/login-local");
    bool setup = request_path_is(req, "/device/setup");
    const cJSON *mode = cJSON_GetObjectItemCaseSensitive(json, "localAuthMode");
    bool setup_password = cJSON_IsString(mode) && strcmp(mode->valuestring, "password") == 0;
    bool setup_no_password = cJSON_IsString(mode) && strcmp(mode->valuestring, "noPassword") == 0;
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    bool authorized = setup || login || jetkvm_access_epoch_valid(jetkvm_access_request_epoch(req));
    uint32_t operation_epoch = atomic_load(&s_epoch);
    jetkvm_password_record_t staged = s_password;
    jetkvm_password_result_t result = JETKVM_PASSWORD_OK;
    const char *status = "200 OK", *error = NULL;
    bool issue = false, became_setup = false;
    login_limit_t *limit = (login || setup) && !s_password_busy ? login_limit(req) : NULL;
    if (setup && (atomic_load(&s_setup) || jetkvm_factory_reset_pending())) {
        status = "409 Conflict"; error = "Setup already completed or factory reset incomplete";
    } else if (setup && (!setup_password && !setup_no_password)) {
        status = "400 Bad Request"; error = "Invalid local authentication mode";
    } else if (setup && setup_no_password && password) {
        status = "400 Bad Request"; error = "Password is not allowed in noPassword mode";
    } else if (!authorized) {
        status = "401 Unauthorized"; error = "Authentication expired";
    } else if (!logout && (s_password_busy || ((login || setup) &&
               (!limit || esp_timer_get_time() < limit->next_attempt_us)))) {
        status = "429 Too Many Requests"; error = "Try again later";
    } else if (login) {
        s_password_busy = true;
        jetkvm_access_unlock();
        result = jetkvm_password_verify(&staged, cJSON_IsString(password) ? password->valuestring : NULL, &s_backend);
        xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
        s_password_busy = false;
        if (operation_epoch != atomic_load(&s_epoch)) result = JETKVM_PASSWORD_WRONG_MODE;
        issue = result == JETKVM_PASSWORD_OK;
    } else if (!logout) {
        jetkvm_password_action_t action = req->method == HTTP_POST ? JETKVM_PASSWORD_CREATE :
            req->method == HTTP_PUT ? JETKVM_PASSWORD_UPDATE : JETKVM_PASSWORD_DISABLE;
        s_password_busy = true;
        jetkvm_access_unlock();
        result = setup && setup_no_password ? JETKVM_PASSWORD_OK : jetkvm_password_change(&staged, action,
            cJSON_IsString(action == JETKVM_PASSWORD_UPDATE ? old : password) ?
                (action == JETKVM_PASSWORD_UPDATE ? old : password)->valuestring : NULL,
            cJSON_IsString(action == JETKVM_PASSWORD_CREATE ? password : next) ?
                (action == JETKVM_PASSWORD_CREATE ? password : next)->valuestring : NULL, &s_backend);
        xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
        s_password_busy = false;
        if (!jetkvm_access_epoch_valid(operation_epoch)) result = JETKVM_PASSWORD_WRONG_MODE;
        if (setup && (atomic_load(&s_setup) || jetkvm_factory_reset_pending()))
            result = JETKVM_PASSWORD_WRONG_MODE;
        if (result == JETKVM_PASSWORD_OK) {
            if (!save_password(&staged, NULL)) result = JETKVM_PASSWORD_STORAGE_ERROR;
            else {
                s_password = staged;
                /* A valid persisted record is the setup marker, including an
                 * explicit noPassword choice. Reset erases both atomically. */
                became_setup = !atomic_exchange(&s_setup, true);
            }
        }
        issue = result == JETKVM_PASSWORD_OK && staged.enabled;
        if (action == JETKVM_PASSWORD_CREATE) status = "201 Created";
    }
    if (result == JETKVM_PASSWORD_DENIED) {
        /* Upstream ratelimit.go: five failures are answered with 401, the
         * next ones lock the endpoint for 15 minutes, doubling per lockout up
         * to one hour. A successful login clears the counters. */
        if (limit) {
            limit->expires_us = esp_timer_get_time() + (LOGIN_LOCKOUT_US << LOGIN_MAX_BACKOFF);
            if (++limit->failures >= LOGIN_MAX_ATTEMPTS) {
                limit->next_attempt_us = esp_timer_get_time() +
                    (LOGIN_LOCKOUT_US << limit->lockouts);
                if (limit->lockouts < LOGIN_MAX_BACKOFF) ++limit->lockouts;
                limit->failures = 0;
            }
        }
        status = "401 Unauthorized"; error = "Invalid password";
    } else if (result != JETKVM_PASSWORD_OK) {
        status = result == JETKVM_PASSWORD_STORAGE_ERROR || result == JETKVM_PASSWORD_CRYPTO_ERROR ?
            "500 Internal Server Error" : "400 Bad Request";
        error = "Password operation failed";
    }
    wipe(&staged, sizeof(staged));
    char cookie[192] = {0};
    if (!error) {
        if (limit) memset(limit, 0, sizeof(*limit));
        if (logout) clear_token();
        else rotate_token(issue);
        /* The cookie of this port (cookie_has()). With TLS disabled again,
         * the Secure cookie of an HTTPS login stays in the browser unused,
         * and the HTTP login stores its own. */
        snprintf(cookie, sizeof(cookie), "%s%s; Path=/; Max-Age=%u; %s",
                 cookie_name(req), s_token, issue ? TOKEN_SECONDS : 0, cookie_flags(req));
    }
    /* Password strings are never logged or retained after derivation. */
    for (cJSON *field = json ? json->child : NULL; field; field = field->next)
        if (cJSON_IsString(field) && field->valuestring) wipe(field->valuestring, strlen(field->valuestring));
    cJSON_Delete(json);
    esp_err_t err;
    if (error) err = json_error(req, status, error);
    else {
        httpd_resp_set_status(req, status);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
        httpd_resp_set_hdr(req, "Set-Cookie", cookie);
        if (logout) httpd_resp_set_hdr(req, "Connection", "close");
        err = httpd_resp_sendstr(req, "{}");
    }
    wipe(cookie, sizeof(cookie));
    jetkvm_access_unlock();
    if (became_setup && s_setup_listener) s_setup_listener();
    return logout ? ESP_FAIL : err;
}
static esp_err_t guarded_handler(httpd_req_t *req)
{
    guarded_route_t *route = req->user_ctx;
    /* A handler compiled against a different httpd_req_t layout reads a
     * stale field here; fail the request instead of dereferencing NULL. */
    if (!route || !route->original.uri)
        return json_error(req, "500 Internal Server Error", "Route registration incomplete");
    bool public = strcmp(route->original.uri, "/device/status") == 0 ||
                  strcmp(route->original.uri, "/device/setup") == 0 ||
                  strcmp(route->original.uri, "/auth/login-local") == 0;
    bool upload = strcmp(route->original.uri, "/storage/upload") == 0;
    if ((public ? jetkvm_access_check_host(req) : jetkvm_access_check_request(req, false)) != ESP_OK)
        return jetkvm_access_rejection_result(req);
    bool credential = strncmp(route->original.uri, "/auth/", 6) == 0;
    bool signal = strcmp(route->original.uri, "/webrtc/signal") == 0;
    bool storage_control = !upload && req->method != HTTP_GET &&
                           strncmp(route->original.uri, "/storage/", 9) == 0;
    /* Storage control responses close: their handlers may leave stalled
     * bodies unread. Other JSON responses keep their connection. */
    bool close_response = storage_control;
    if (close_response) httpd_resp_set_hdr(req, "Connection", "close");
    bool locked = !public && !upload && !credential && !signal;
    if (locked && !jetkvm_access_lock_epoch(jetkvm_access_request_epoch(req)))
        return json_error(req, "401 Unauthorized", "Authentication expired");
    req->user_ctx = route->original.user_ctx;
    esp_err_t err = route->original.handler(req);
    req->user_ctx = route;
    if (locked) jetkvm_access_unlock();
    /* Storage errors must not drain stalled bodies. */
    return close_response ? ESP_FAIL : err;
}
esp_err_t jetkvm_access_register(httpd_handle_t server, const httpd_uri_t *uri)
{
    access_listener_t *owner = listener(server);
    if (!owner || owner->count == ROUTES_PER_SERVER) return ESP_ERR_NO_MEM;
    guarded_route_t *route = &owner->routes[owner->count];
    route->original = *uri;
    httpd_uri_t guarded = *uri;
    guarded.handler = guarded_handler;
    guarded.user_ctx = route;
    esp_err_t err = httpd_register_uri_handler(server, &guarded);
    if (err == ESP_OK) ++owner->count;
    return err;
}
esp_err_t jetkvm_access_attach(httpd_handle_t server)
{
    access_listener_t *owner = NULL;
    for (size_t i = 0; i < 2; ++i) if (!s_listeners[i].server) { owner = &s_listeners[i]; break; }
    if (!owner) return ESP_ERR_NO_MEM;
    *owner = (access_listener_t){.server = server};
    const httpd_uri_t routes[] = {
        {.uri="/device/setup", .method=HTTP_POST, .handler=auth_handler},
        {.uri="/auth/login-local", .method=HTTP_POST, .handler=auth_handler},
        {.uri="/auth/logout", .method=HTTP_POST, .handler=auth_handler},
        {.uri="/auth/password-local", .method=HTTP_POST, .handler=auth_handler},
        {.uri="/auth/password-local", .method=HTTP_PUT, .handler=auth_handler},
        {.uri="/auth/local-password", .method=HTTP_DELETE, .handler=auth_handler},
    };
    for (size_t i = 0; i < sizeof(routes)/sizeof(routes[0]); ++i) {
        esp_err_t err = jetkvm_access_register(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
void jetkvm_access_detach(httpd_handle_t server)
{
    access_listener_t *owner = listener(server);
    if (owner) memset(owner, 0, sizeof(*owner)); /* Only after HTTPD joined. */
}
esp_err_t jetkvm_access_init(void (*revoke_local)(void))
{
    if (s_mutex) return ESP_OK;
    if (psa_crypto_init() != PSA_SUCCESS) return ESP_FAIL;
    jetkvm_password_defaults(&s_password);
    atomic_store(&s_idle_minutes, 0);
    atomic_store(&s_local_access_off, false);
    atomic_store(&s_force_https, false);
    atomic_store(&s_https_port, 0);
    bool setup = false;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("jk_access", NVS_READONLY, &handle);
    if (err == ESP_OK) {
        size_t size = sizeof(s_password);
        err = nvs_get_blob(handle, "password", &s_password, &size);
        nvs_close(handle);
        if (err == ESP_ERR_NVS_NOT_FOUND) { jetkvm_password_defaults(&s_password); err = ESP_OK; }
        else if (err == ESP_OK && size != sizeof(s_password)) err = ESP_ERR_INVALID_SIZE;
        else if (err == ESP_OK) setup = true;
        nvs_handle_t names;
        if (nvs_open("jk_access", NVS_READWRITE, &names) == ESP_OK) {
            load_extra_host_names(names);
            uint16_t minutes = 0;
            if (nvs_get_u16(names, "idle_minutes", &minutes) == ESP_OK &&
                minutes <= JETKVM_ACCESS_MAX_IDLE_MINUTES) atomic_store(&s_idle_minutes, minutes);
            uint8_t off = 0;
            if (nvs_get_u8(names, "ts_only", &off) == ESP_OK) {
                atomic_store(&s_local_access_off, off == 1);
                if (nvs_set_u8(names, "local_disabled", off) == ESP_OK &&
                    nvs_erase_key(names, "ts_only") == ESP_OK)
                    (void)nvs_commit(names);
            } else if (nvs_get_u8(names, "local_disabled", &off) == ESP_OK) {
                atomic_store(&s_local_access_off, off == 1);
            }
            uint8_t force = 0;
            if (nvs_get_u8(names, "force_https", &force) == ESP_OK)
                atomic_store(&s_force_https, force == 1);
            nvs_close(names);
        }
    } else if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err != ESP_OK || !jetkvm_password_record_valid(&s_password)) return ESP_FAIL;
    s_mutex = xSemaphoreCreateRecursiveMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;
    s_revoke_local = revoke_local;
    atomic_store(&s_epoch, 1);
    atomic_store(&s_expiry, xTaskGetTickCount());
    atomic_store(&s_enabled, s_password.enabled != 0);
    atomic_store(&s_setup, setup);
    return ESP_OK;
}
