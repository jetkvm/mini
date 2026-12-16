#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jetkvm_wireguard.h"
#include "lwip/dns.h"
#include "lwip/tcpip.h"
#include "nvs.h"
#include "wireguard_config.h"
#include "wireguard_tunnel.h"
#include "wireguardif.h"

#define PRIVATE_KEY "YNqHbfBQKaGvzefSSbEMZZVnZJJoQvwUMqyZbNdWjEc="
#define PUBLIC_KEY "hQ1BK1DyC1iMjvW8yDoUgPI1Y9EX6PMYFGqDqE/tlVM="
#define SERVER_KEY "xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg="
#define OTHER_KEY "TrMvSoP4jYQlY6RIzBgbssQqY3vxI2Pi+y71lOWWXX0="
#define PRESHARED_KEY "FpCyhws9cxwWoV4xELtfJvjJN+zQVRPISllRWgeopVE="

static struct {
    uint8_t blob[8192];
    size_t size;
    bool fails;
} nvs;

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    (void)mode;
    assert(!strcmp(name, "jk_wireguard"));
    *handle = 1;
    return ESP_OK;
}
void nvs_close(nvs_handle_t handle) { (void)handle; }
esp_err_t nvs_commit(nvs_handle_t handle) { (void)handle; return ESP_OK; }
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t size)
{
    (void)handle; (void)key;
    if (nvs.fails) return ESP_FAIL;
    assert(size <= sizeof(nvs.blob));
    memcpy(nvs.blob, value, size);
    nvs.size = size;
    return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *value, size_t *size)
{
    (void)handle; (void)key;
    if (!nvs.size) return ESP_ERR_NVS_NOT_FOUND;
    assert(*size >= nvs.size);
    memcpy(value, nvs.blob, nvs.size);
    *size = nvs.size;
    return ESP_OK;
}

static int64_t clock_ms = 5000;
static time_t wall_clock;
static void (*worker)(void *);
static bool task_fails;
static int64_t run_until_ms;
static jmp_buf paused;
static bool ended;
static int handle_storage;

int64_t esp_timer_get_time(void) { return clock_ms * 1000; }
time_t time(time_t *result) { if (result) *result = wall_clock; return wall_clock; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (SemaphoreHandle_t)&handle_storage; }
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *s) { return (SemaphoreHandle_t)s; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t t) { (void)s; (void)t; return pdTRUE; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) { (void)s; return pdTRUE; }
void vSemaphoreDelete(SemaphoreHandle_t s) { (void)s; }
void vTaskDelay(TickType_t ticks) { clock_ms += ticks; }
QueueHandle_t xQueueCreate(uint32_t l, uint32_t s) { (void)l; (void)s; return (QueueHandle_t)&handle_storage; }
void vQueueDelete(QueueHandle_t queue) { (void)queue; }
BaseType_t xQueueSend(QueueHandle_t q, const void *i, TickType_t t) { (void)q; (void)i; (void)t; return 0; }
BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*fn)(void *), const char *name, uint32_t stack,
                                           void *arg, int priority, TaskHandle_t *task, int core,
                                           uint32_t caps)
{
    (void)name; (void)stack; (void)arg; (void)priority; (void)core; (void)caps;
    if (task_fails) return 0;
    worker = fn;
    ended = false;
    *task = (TaskHandle_t)&handle_storage;
    return pdPASS;
}
void vTaskDeleteWithCaps(TaskHandle_t task) { (void)task; ended = true; worker = NULL; }

/* The worker keeps its state on its stack, so the test acts from inside of
 * its wait: `steps` run one after the other, each after its time. */
typedef struct { int64_t after_ms; void (*act)(void); } step_t;
static const step_t *steps;
BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks)
{
    (void)queue; (void)item;
    if (!ticks) return 0;
    clock_ms += ticks;
    while (steps->act && clock_ms >= run_until_ms) {
        void (*act)(void) = steps->act;
        ++steps;
        run_until_ms = clock_ms + steps->after_ms;
        act();
    }
    if (!steps->act && clock_ms >= run_until_ms) longjmp(paused, 1);
    return 0;
}
static void run_worker(const step_t *script)
{
    assert(worker);
    steps = script;
    run_until_ms = clock_ms + steps->after_ms;
    if (!setjmp(paused)) worker(NULL);
}

static struct {
    bool running, refuses, address_taken;
    unsigned starts, stops, connects;
    jetkvm_wireguard_config_t config;
    uint32_t endpoint;
    uint16_t port;
    int64_t handshake_ms; /* 0 for no session. */
} tunnel;

bool wireguard_tunnel_start(const jetkvm_wireguard_config_t *config, udp_recv_fn on_datagram)
{
    (void)on_datagram;
    assert(!tunnel.running);
    ++tunnel.starts;
    tunnel.config = *config;
    tunnel.endpoint = 0;
    tunnel.handshake_ms = 0;
    return tunnel.running = !tunnel.refuses;
}
void wireguard_tunnel_stop(void) { assert(tunnel.running); tunnel.running = false; ++tunnel.stops; }
void wireguard_tunnel_receive(struct pbuf *p, const ip_addr_t *f, uint16_t t) { (void)p; (void)f; (void)t; abort(); }
void wireguard_tunnel_periodic(void) {}
void wireguard_tunnel_connect(size_t peer, const ip_addr_t *endpoint, uint16_t port)
{
    assert(tunnel.running && peer == 0);
    ++tunnel.connects;
    tunnel.endpoint = ip4_addr_get_u32(ip_2_ip4(endpoint));
    tunnel.port = port;
}
bool wireguard_tunnel_peer(size_t peer, wireguard_tunnel_peer_t *state)
{
    if (!tunnel.running) return false;
    *state = (wireguard_tunnel_peer_t){0};
    if (peer) return true;
    state->endpoint = tunnel.endpoint;
    state->port = tunnel.port;
    state->has_session = tunnel.handshake_ms != 0;
    state->session_age_ms = (uint32_t)(clock_ms - tunnel.handshake_ms);
    state->rx_bytes = 5000000000ULL;
    return true;
}
uint16_t wireguard_tunnel_port(void) { return tunnel.running ? 41000 : 0; }
bool wireguard_tunnel_address(uint8_t ipv4[4]) { (void)ipv4; return tunnel.running; }
bool wireguard_tunnel_address_taken(const jetkvm_wireguard_config_t *config) { (void)config; return tunnel.address_taken; }
bool wireguardif_lwip_lock(void) { return false; }
void wireguardif_lwip_unlock(bool acquired) { (void)acquired; }
bool wireguardif_is_wireguard_packet(const uint8_t *d, size_t l) { (void)d; (void)l; abort(); }
struct pbuf *pbuf_coalesce(struct pbuf *p, pbuf_layer layer) { (void)p; (void)layer; abort(); }
u8_t pbuf_free(struct pbuf *p) { (void)p; abort(); }
err_t tcpip_callback(void (*function)(void *), void *arg) { function(arg); return ERR_OK; }
void wireguard_random_bytes(void *d, size_t l) { (void)d; (void)l; abort(); }
uint32_t wireguard_sys_now(void) { return (uint32_t)clock_ms; }
void wireguard_tai64n_now(uint8_t *d) { (void)d; abort(); }
bool wireguard_is_under_load(void) { return false; }

static struct {
    unsigned lookups;
    char name[128];
    dns_found_callback found;
    void *arg;
} dns;
err_t dns_gethostbyname_addrtype(const char *name, ip_addr_t *address, dns_found_callback found,
                                 void *arg, u8_t type)
{
    (void)type;
    if (ip4addr_aton(name, ip_2_ip4(address))) return ERR_OK;
    ++dns.lookups;
    snprintf(dns.name, sizeof(dns.name), "%s", name);
    dns.found = found;
    dns.arg = arg;
    return ERR_INPROGRESS;
}
static void dns_answers(const char *text)
{
    ip_addr_t address;
    if (text) assert(ip4addr_aton(text, ip_2_ip4(&address)));
    dns.found(dns.name, text ? &address : NULL, dns.arg);
}

static bool tailscale_on;
static void (*while_tailscale_is_read)(void);
static bool tailscale_config(jetkvm_tailscale_config_t *config, void *ctx)
{
    (void)ctx;
    memset(config, 0, sizeof(*config));
    config->enabled = tailscale_on;
    void (*then)(void) = while_tailscale_is_read;
    while_tailscale_is_read = NULL;
    if (then) then();
    return true;
}
static bool tailscale_status(jetkvm_tailscale_status_t *status, void *ctx)
{
    (void)ctx;
    memset(status, 0, sizeof(*status));
    return true;
}
static const char *tailscale_set(const jetkvm_tailscale_config_t *config, void *ctx)
{
    (void)ctx;
    tailscale_on = config->enabled;
    return NULL;
}

/* Takes `params`. */
static cJSON *rpc(const char *method, cJSON *params)
{
    static char response[16384];
    jetkvm_control_context_t context = {0};
    size_t length = 0;
    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(request, "id", 1);
    cJSON_AddStringToObject(request, "method", method);
    cJSON_AddItemToObject(request, "params", params ? params : cJSON_CreateObject());
    char *text = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);
    assert(jetkvm_control_handle_rpc_with_context(&context, (const uint8_t *)text, strlen(text),
        response, sizeof(response), &length) == JETKVM_CONTROL_RESPONSE_READY);
    free(text);
    cJSON *json = cJSON_Parse(response);
    assert(json);
    return json;
}
static cJSON *result(const char *method, cJSON *params)
{
    cJSON *response = rpc(method, params);
    cJSON *value = cJSON_DetachItemFromObject(response, "result");
    if (!value) fprintf(stderr, "%s: %s\n", method, cJSON_PrintUnformatted(response));
    assert(value);
    cJSON_Delete(response);
    return value;
}
static bool refused(const char *method, cJSON *params, const char *reason)
{
    cJSON *response = rpc(method, params);
    char *text = cJSON_PrintUnformatted(cJSON_GetObjectItem(response, "error"));
    bool matches = text && strstr(text, reason);
    if (!matches) fprintf(stderr, "expected \"%s\" in %s\n", reason, text ? text : "a result");
    free(text);
    cJSON_Delete(response);
    return matches;
}
static cJSON *with(const char *name, cJSON *value)
{
    cJSON *params = cJSON_CreateObject();
    cJSON_AddItemToObject(params, name, value);
    return params;
}
static cJSON *config_text(const char *text) { return with("text", cJSON_CreateString(text)); }
static cJSON *parsed(const char *text)
{
    cJSON *settings = result("parseWireguardConfig", config_text(text));
    cJSON_DeleteItemFromObject(settings, "ipv6_left_out");
    return settings;
}
static cJSON *enabled(cJSON *settings, bool on)
{
    cJSON_ReplaceItemInObject(settings, "enabled", cJSON_CreateBool(on));
    return with("settings", settings);
}
static const char *text_of(const cJSON *object, const char *name)
{
    const cJSON *item = cJSON_GetObjectItem(object, name);
    return item ? item->valuestring : "";
}
static cJSON *status_peer(cJSON **status)
{
    *status = result("getWireguardStatus", NULL);
    return cJSON_GetArrayItem(cJSON_GetObjectItem(*status, "peers"), 0);
}
static bool status_is(const char *field, const char *expected)
{
    cJSON *status, *peer = status_peer(&status);
    bool same = !strcmp(text_of(!strcmp(field, "error") ? status : peer, field), expected);
    cJSON_Delete(status);
    return same;
}
static bool unanswered(void)
{
    cJSON *status, *peer = status_peer(&status);
    bool set = cJSON_IsTrue(cJSON_GetObjectItem(peer, "unanswered"));
    cJSON_Delete(status);
    return set;
}

#define CONF "\xef\xbb\xbf# Home VPN\r\n[Interface]\r\nPrivateKey = " PRIVATE_KEY "\r\n" \
    "Address = fd00::5/64, 10.8.0.5/24\r\nDNS = 10.8.0.1\r\nMTU = 1380\r\n" \
    "PostUp = iptables -A FORWARD -i %i -j ACCEPT\r\n\r\n" \
    "[Peer]\r\nPublicKey = " SERVER_KEY "\r\nPresharedKey = " PRESHARED_KEY "\r\n" \
    "Endpoint = vpn.example.com\r\nAllowedIPs = 10.8.0.1/24, 0.0.0.0/0, ::/0 # all"

static void test_parse(void)
{
    cJSON *settings = result("parseWireguardConfig", config_text(CONF));
    assert(cJSON_IsTrue(cJSON_GetObjectItem(settings, "ipv6_left_out")));
    assert(cJSON_IsFalse(cJSON_GetObjectItem(settings, "enabled")));
    assert(!strcmp(text_of(settings, "private_key"), PRIVATE_KEY));
    cJSON *addresses = cJSON_GetObjectItem(settings, "addresses");
    assert(cJSON_GetArraySize(addresses) == 1 &&
           !strcmp(addresses->child->valuestring, "10.8.0.5/24"));
    cJSON *peer = cJSON_GetObjectItem(settings, "peers")->child;
    assert(cJSON_GetArraySize(cJSON_GetObjectItem(peer, "allowed_ips")) == 2);
    /* A server cannot reach a silent device behind a router. */
    assert(cJSON_GetObjectItem(peer, "persistent_keepalive")->valueint == 25);
    cJSON_Delete(settings);
    settings = result("parseWireguardConfig", config_text(CONF "\r\nPersistentKeepalive = off"));
    peer = cJSON_GetObjectItem(settings, "peers")->child;
    assert(cJSON_GetObjectItem(peer, "persistent_keepalive")->valueint == 0);
    cJSON_Delete(settings);

    static const struct { const char *text, *error; } bad[] = {
        {"", "no [Interface] or [Peer]"},
        {"hello world", "line 1: expected key = value"},
        {"PrivateKey = x", "outside"},
        {"[Interface]\n\n[Foo]", "line 3: unknown section [Foo]"},
        {"[Interface]\nColour = blue", "line 2: unknown option Colour"},
        {"[Peer]\nColour = blue", "line 2: unknown option Colour"},
        {"[Interface]\nListenPort = 70000", "ListenPort must be a number"},
        {"[Interface]\nMTU = big", "MTU must be a number"},
        {"[Interface]\nAddress = 10.0.0.1/24, 10.0.1.1/24", "only one IPv4 address"},
        {"[Interface]\nAddress = fd00::5/64", "needs an IPv4 address"},
        {"[Peer]\nEndpoint = [2001:db8::1]:51820", "IPv6 endpoints"},
        {"[Peer]\nAllowedIPs=1.0.0.0/8,2.0.0.0/8,3.0.0.0/8,4.0.0.0/8,5.0.0.0/8,6.0.0.0/8,7.0.0.0/8,"
         "8.0.0.0/8,9.0.0.0/8", "at most 8 IPv4 ranges"},
        {"[Peer]\n[Peer]\n[Peer]\n[Peer]\n[Peer]\n[Peer]\n[Peer]\n[Peer]\n[Peer]",
         "line 9: at most 8 peers"},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
        assert(refused("parseWireguardConfig", config_text(bad[i].text), bad[i].error));
}

#define INTERFACE "[Interface]\nPrivateKey = " PRIVATE_KEY "\nAddress = 10.8.0.5/24\n"
#define PEER(key, rest) "[Peer]\nPublicKey = " key "\n" rest "\n"
#define RANGE "AllowedIPs = 10.8.0.0/24"

static void test_refused_settings(void)
{
    static const struct { const char *text, *error; } bad[] = {
        {"[Interface]\nAddress = 10.8.0.5/24\n" PEER(SERVER_KEY, RANGE), "no PrivateKey"},
        {"[Interface]\nPrivateKey = " PRIVATE_KEY "\n" PEER(SERVER_KEY, RANGE), "no Address"},
        {INTERFACE, "no [Peer] section"},
        {"[Interface]\nPrivateKey = c2hvcnQ=\nAddress = 10.8.0.5/24\n" PEER(SERVER_KEY, RANGE),
         "private key is not a valid"},
        {"[Interface]\nPrivateKey = " PRIVATE_KEY "\nAddress = 10.8.0.256\n" PEER(SERVER_KEY, RANGE),
         "not a valid IPv4 address"},
        {"[Interface]\nPrivateKey = " PRIVATE_KEY "\nAddress = 127.0.0.1\n" PEER(SERVER_KEY, RANGE),
         "cannot be used in a VPN"},
        {INTERFACE "MTU = 900\n" PEER(SERVER_KEY, RANGE), "between 1280 and 1500"},
        {INTERFACE PEER(SERVER_KEY, "Endpoint = vpn.example.com:51820"), "at least one allowed"},
        {INTERFACE PEER(SERVER_KEY, "AllowedIPs = 10.8.0.0/33"), "not a valid IPv4 range"},
        {INTERFACE PEER(SERVER_KEY, RANGE "\nEndpoint = vpn example.com:1"), "endpoint must be"},
        {INTERFACE PEER(SERVER_KEY, RANGE "\nEndpoint = vpn.example.com:0"), "endpoint must be"},
        {INTERFACE PEER(SERVER_KEY, RANGE) PEER(SERVER_KEY, RANGE), "same public key"},
        {INTERFACE PEER(PUBLIC_KEY, RANGE), "own public key"},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
        assert(refused("setWireguardSettings", enabled(parsed(bad[i].text), true), bad[i].error));
    assert(!nvs.size && !worker);
}

static void expect_no_key(const char *method)
{
    cJSON *json = result(method, NULL);
    char *text = cJSON_PrintUnformatted(json);
    assert(!strstr(text, PRIVATE_KEY) && !strstr(text, PRESHARED_KEY));
    free(text);
    cJSON_Delete(json);
}

static void turn_off(void)
{
    cJSON_Delete(result("setWireguardSettings",
                        enabled(result("getWireguardSettings", NULL), false)));
}

static void lookup_fails(void)
{
    assert(tunnel.running && dns.lookups == 1 && !strcmp(dns.name, "vpn.example.com"));
    assert(!tunnel.connects && status_is("endpoint", "vpn.example.com:51820"));
    dns_answers(NULL);
}
static void name_is_reported(void)
{
    assert(status_is("unresolvedHost", "vpn.example.com") && !unanswered());
    assert(dns.lookups == 1);
}
static void second_lookup(void) { assert(dns.lookups == 2); dns_answers("203.0.113.9"); }
static void connected(void)
{
    assert(tunnel.connects == 1 && tunnel.port == 51820);
    assert(status_is("endpoint", "203.0.113.9:51820") && status_is("unresolvedHost", ""));
}
static void no_answer_yet(void)
{
    cJSON *status = result("getWireguardStatus", NULL);
    assert(unanswered() && strstr(text_of(status, "error"), "clock is not set"));
    cJSON_Delete(status);
    wall_clock = 1800000000;
}
static void no_answer_with_clock(void)
{
    assert(unanswered() && status_is("error", ""));
    tunnel.handshake_ms = clock_ms;
    if (dns.lookups > 2) dns_answers("203.0.113.9");
}
static void answered(void)
{
    cJSON *status, *peer = status_peer(&status);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(status, "up")) && !strcmp(text_of(status, "publicKey"), PUBLIC_KEY));
    assert(cJSON_GetObjectItem(peer, "secondsSinceHandshake")->valuedouble >= 4);
    assert(cJSON_GetObjectItem(peer, "rxBytes")->valuedouble == 5000000000.0);
    cJSON_Delete(status);
    assert(!unanswered());
    expect_no_key("getWireguardStatus");
    dns.lookups = tunnel.connects = 0;
}
static void session_holds(void) { assert(!dns.lookups); }
static void session_ended(void) { assert(dns.lookups == 1); dns_answers("203.0.113.77"); }
static void followed(void)
{
    assert(status_is("endpoint", "203.0.113.77:51820") && unanswered());
}
static struct {
    dns_found_callback found;
    void *arg;
    ip_addr_t answer;
} earlier;
static void saved_again(void)
{
    earlier.found = dns.found;
    earlier.arg = dns.arg;
    assert(ip4addr_aton("192.0.2.1", ip_2_ip4(&earlier.answer)));
    tunnel.connects = 0;
    cJSON_Delete(result("setWireguardSettings",
                        enabled(result("getWireguardSettings", NULL), true)));
    cJSON *status = result("getWireguardStatus", NULL);
    assert(tunnel.running && cJSON_IsFalse(cJSON_GetObjectItem(status, "up")) &&
           !cJSON_GetArraySize(cJSON_GetObjectItem(status, "peers")));
    cJSON_Delete(status);
    tunnel.starts = tunnel.stops = 0;
}
static void restarted_with_keys(void)
{
    assert(tunnel.stops == 1 && tunnel.starts == 1 && tunnel.running);
    assert(!strcmp(tunnel.config.private_key, PRIVATE_KEY) &&
           !strcmp(tunnel.config.peers[0].preshared_key, PRESHARED_KEY));
}
static void late_answer(void)
{
    assert(dns.lookups == 2 && !tunnel.connects);
    earlier.found("vpn.example.com", &earlier.answer, earlier.arg);
}
static void late_answer_ignored(void)
{
    assert(!tunnel.connects);
    dns_answers("203.0.113.9");
}
static void own_answer_used(void)
{
    assert(tunnel.connects == 1 && status_is("endpoint", "203.0.113.9:51820"));
    turn_off();
}

static void test_connection(void)
{
    static const step_t script[] = {
        {1000, lookup_fails}, {1000, name_is_reported}, {5000, second_lookup}, {1000, connected},
        {16000, no_answer_yet}, {1000, no_answer_with_clock}, {5000, answered},
        {120000, session_holds}, {60000, session_ended}, {1000, followed}, {1, saved_again},
        {2000, restarted_with_keys}, {1, late_answer}, {1000, late_answer_ignored},
        {1000, own_answer_used}, {600000, NULL},
    };
    cJSON_Delete(result("setWireguardSettings", enabled(parsed(CONF), true)));
    expect_no_key("getWireguardSettings");
    run_worker(script);
    assert(ended && !tunnel.running);
    cJSON *status = result("getWireguardStatus", NULL);
    assert(cJSON_IsFalse(cJSON_GetObjectItem(status, "enabled")) &&
           cJSON_IsFalse(cJSON_GetObjectItem(status, "up")) &&
           !cJSON_GetArraySize(cJSON_GetObjectItem(status, "peers")));
    cJSON_Delete(status);
}

static void tunnel_refused(void)
{
    assert(tunnel.starts == 1 && !status_is("error", ""));
    tunnel.refuses = false;
}
static void tunnel_started_later(void)
{
    assert(tunnel.starts == 2 && tunnel.running && status_is("error", ""));
    turn_off();
}

static void test_start_retry(void)
{
    static const step_t script[] = {
        {2000, tunnel_refused}, {6000, tunnel_started_later}, {600000, NULL},
    };
    tunnel.starts = 0;
    tunnel.refuses = true;
    cJSON_Delete(result("setWireguardSettings",
                        enabled(result("getWireguardSettings", NULL), true)));
    run_worker(script);
    assert(ended);
}

#define ADDRESS_TAKEN "The address in the VPN is also the Mini's address in its local network."
static void address_is_taken(void)
{
    assert(!tunnel.running && !tunnel.starts && status_is("error", ADDRESS_TAKEN));
    tunnel.address_taken = false;
}
static void address_is_free(void)
{
    assert(tunnel.running && status_is("error", ""));
    tunnel.address_taken = true;
}
static void address_is_taken_again(void)
{
    assert(!tunnel.running && status_is("error", ADDRESS_TAKEN));
    tunnel.address_taken = false;
}
static void address_is_free_again(void)
{
    assert(tunnel.running && status_is("error", ""));
    turn_off();
}

static void test_address_of_the_local_network(void)
{
    static const step_t script[] = {
        {2000, address_is_taken}, {6000, address_is_free}, {1000, address_is_taken_again},
        {6000, address_is_free_again}, {600000, NULL},
    };
    cJSON_Delete(result("setWireguardSettings",
                        enabled(result("getWireguardSettings", NULL), true)));
    tunnel.starts = 0;
    tunnel.address_taken = true;
    run_worker(script);
    assert(ended);
}

static void test_masks(void)
{
    cJSON *settings = result("getWireguardSettings", NULL);
    cJSON *peer = cJSON_GetObjectItem(settings, "peers")->child;
    assert(!strcmp(text_of(settings, "private_key"), JETKVM_WIREGUARD_SECRET_MASK) &&
           !strcmp(text_of(peer, "preshared_key"), JETKVM_WIREGUARD_SECRET_MASK));
    cJSON_ReplaceItemInObject(peer, "public_key", cJSON_CreateString(OTHER_KEY));
    assert(refused("setWireguardSettings", with("settings", settings), "enter the preshared key"));
}

static void test_failures_change_nothing(void)
{
    static uint8_t before[sizeof(nvs.blob)];
    memcpy(before, nvs.blob, sizeof(before));
    nvs.fails = true;
    assert(refused("setWireguardSettings",
                   enabled(parsed(INTERFACE PEER(OTHER_KEY, RANGE)), true), "could not save"));
    nvs.fails = false;
    static const step_t script[] = {{600000, NULL}};
    run_worker(script);
    assert(ended && !tunnel.running && !memcmp(before, nvs.blob, sizeof(before)));
    task_fails = true;
    assert(refused("setWireguardSettings",
                   enabled(parsed(INTERFACE PEER(OTHER_KEY, RANGE)), true), "not enough memory"));
    task_fails = false;
    tunnel.address_taken = true;
    assert(refused("setWireguardSettings",
                   enabled(parsed(INTERFACE PEER(OTHER_KEY, RANGE)), true), "local network"));
    tunnel.address_taken = false;
    assert(!memcmp(before, nvs.blob, sizeof(before)));
}

static void tailscale_turns_on(void)
{
    cJSON *tailscale = cJSON_CreateObject();
    cJSON_AddBoolToObject(tailscale, "enabled", true);
    cJSON_Delete(rpc("setTailscaleConfig", tailscale));
}

static void wireguard_replaces_tailscale(void)
{
    tailscale_on = false;
    cJSON_Delete(result("setWireguardSettings",
                        enabled(result("getWireguardSettings", NULL), true)));
}

static bool both_on(void)
{
    cJSON *stored = result("getWireguardSettings", NULL);
    bool both = tailscale_on && cJSON_IsTrue(cJSON_GetObjectItem(stored, "enabled"));
    cJSON_Delete(stored);
    return both;
}

static void test_one_vpn_at_a_time(void)
{
    cJSON *tailscale = cJSON_CreateObject();
    cJSON_AddBoolToObject(tailscale, "enabled", true);
    tailscale_on = true;
    assert(refused("setWireguardSettings",
                   enabled(result("getWireguardSettings", NULL), true), "Turn off Tailscale first"));
    turn_off();
    tailscale_on = false;
    cJSON_Delete(result("setWireguardSettings",
                        enabled(result("getWireguardSettings", NULL), true)));
    assert(refused("setTailscaleConfig", tailscale, "Turn off WireGuard first") && !tailscale_on);

    /* Tailscale turns on from another task after the WireGuard enable has
     * read it as off, and before WireGuard has stored its settings. */
    turn_off();
    while_tailscale_is_read = tailscale_turns_on;
    cJSON_Delete(rpc("setWireguardSettings", enabled(result("getWireguardSettings", NULL), true)));
    assert(!both_on());

    /* A new control server is stored with the rest of Tailscale's settings,
     * which were read before WireGuard took over. */
    static const char *const servers[] = {"", "https://headscale.example.com"};
    for (size_t i = 0; i < 2; ++i) {
        turn_off();
        tailscale_on = true;
        while_tailscale_is_read = wireguard_replaces_tailscale;
        cJSON *server = cJSON_CreateObject();
        cJSON_AddStringToObject(server, "controlURL", servers[i]);
        cJSON_Delete(rpc("setTailscaleControlURL", server));
        assert(!both_on());
    }
    turn_off();
    tailscale_on = false;
}

static void test_removed(void)
{
    cJSON *none = cJSON_Parse("{\"enabled\":false,\"addresses\":[],\"peers\":[]}");
    cJSON_Delete(result("setWireguardSettings", with("settings", none)));
    for (size_t i = 0; i + sizeof(PRIVATE_KEY) <= nvs.size; ++i)
        assert(memcmp(nvs.blob + i, PRIVATE_KEY, sizeof(PRIVATE_KEY) - 1));
    cJSON *status = result("getWireguardStatus", NULL);
    assert(!cJSON_GetObjectItem(status, "publicKey"));
    cJSON_Delete(status);
}

int main(int argc, char **argv)
{
    (void)argv;
    jetkvm_tailscale_context_t tailscale = {.get_status = tailscale_status,
        .get_config = tailscale_config, .set_config = tailscale_set};
    jetkvm_control_set_default_tailscale_context(&tailscale);
    if (argc > 1) {
        nvs.size = 100;
        memset(nvs.blob, 0xff, nvs.size);
    }
    assert(jetkvm_wireguard_init() == ESP_OK && !worker);
    jetkvm_wireguard_context_t wireguard;
    jetkvm_wireguard_fill_control_context(&wireguard);
    jetkvm_control_set_default_wireguard_context(&wireguard);
    if (argc > 1) {
        cJSON *settings = result("getWireguardSettings", NULL);
        assert(cJSON_IsFalse(cJSON_GetObjectItem(settings, "enabled")));
        cJSON_Delete(settings);
        puts("WireGuard settings: unusable stored settings: PASS");
        return 0;
    }
    test_parse();
    test_refused_settings();
    test_connection();
    test_masks();
    test_start_retry();
    test_address_of_the_local_network();
    test_failures_change_nothing();
    test_one_vpn_at_a_time();
    test_removed();
    puts("WireGuard settings: files, refusals, look-ups, status, keys and one VPN at a time: PASS");
    return 0;
}
