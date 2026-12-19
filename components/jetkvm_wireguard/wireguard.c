#include "jetkvm_wireguard.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "crypto/refc/x25519.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/dns.h"
#include "lwip/tcpip.h"
#include "nvs.h"
#include "wireguard_config.h"
#include "wireguard_tunnel.h"
#include "wireguardif.h"

#define NVS_NAMESPACE "jk_wireguard"
#define NVS_KEY "config_v1"
#define PERIOD_MS 400
#define DATAGRAMS_MAX 64
/* The page that changes the settings can be open through the tunnel. Its reply
 * leaves before the tunnel does. */
#define REPLY_TIME_MS 300
#define START_RETRY_MS 5000
#define ANSWER_GRACE_MS 15000
/* A WireGuard session ends 180 s after its handshake. */
#define SESSION_LIFE_MS 180000
#define RESOLVE_AGAIN_MS 30000
#define RESOLVE_RETRY_MS 5000

static const char *TAG = "wireguard";

static SemaphoreHandle_t s_mutex;
static TaskHandle_t s_task;
static atomic_uint s_generation;
/* Read and written only by tasks with the cache enabled. */
static EXT_RAM_BSS_ATTR jetkvm_wireguard_config_t s_config;
static EXT_RAM_BSS_ATTR jetkvm_wireguard_status_t s_status;
static char s_public_key[JETKVM_WIREGUARD_KEY_CAPACITY];

typedef struct {
    struct pbuf *packet;
    uint32_t address; /* Network byte order. */
    uint16_t port;
} datagram_t;
/* Exists while the worker runs. */
static QueueHandle_t s_datagrams;

typedef struct {
    int64_t next_lookup_ms;
    int64_t handshake_ms; /* 0 before the first handshake. */
    uint16_t port;
    bool looking_up, connected, unresolved;
    char host[JETKVM_WIREGUARD_ENDPOINT_CAPACITY];
} peer_state_t;

/* The answers of lwIP's resolver, guarded by lwIP's state. An answer can come
 * after the tunnel that asked has gone: `tunnel` tells them apart. */
static struct {
    uint16_t tunnel;
    struct {
        bool done;
        uint32_t address;
    } peers[JETKVM_WIREGUARD_PEERS_MAX];
} s_answers;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void derive_public_key(const char *private_key, char public_key[JETKVM_WIREGUARD_KEY_CAPACITY])
{
    uint8_t scalar[32], point[32];
    size_t length = JETKVM_WIREGUARD_KEY_CAPACITY;
    public_key[0] = '\0';
    if (wireguard_parse_key(private_key, scalar)) {
        (void)x25519_base(point, scalar, 1);
        if (!wireguard_base64_encode(point, sizeof(point), public_key, &length)) public_key[0] = '\0';
    }
    memset(scalar, 0, sizeof(scalar));
}

/* ---- Worker ------------------------------------------------------------- */

static void on_datagram(void *arg, struct udp_pcb *socket, struct pbuf *packet,
                        const ip_addr_t *from, u16_t port)
{
    (void)arg;
    (void)socket;
    if (packet->next) packet = pbuf_coalesce(packet, PBUF_RAW);
    datagram_t datagram = {.packet = packet, .address = ip4_addr_get_u32(ip_2_ip4(from)),
                           .port = port};
    if (packet->next || !wireguardif_is_wireguard_packet(packet->payload, packet->len) ||
        xQueueSend(s_datagrams, &datagram, 0) != pdTRUE) pbuf_free(packet);
}

static void stop_on_tcpip(void *done)
{
    wireguard_tunnel_stop();
    ++s_answers.tunnel;
    xSemaphoreGive((SemaphoreHandle_t)done);
}

static void stop_tunnel(void)
{
    /* Not on the worker's stack: that is in PSRAM, where no semaphore may be. */
    static StaticSemaphore_t storage;
    SemaphoreHandle_t done = xSemaphoreCreateBinaryStatic(&storage);
    /* Behind the decrypted packets that wait for the TCP/IP thread with a
     * pointer to the interface. */
    while (tcpip_callback(stop_on_tcpip, done) != ERR_OK) vTaskDelay(pdMS_TO_TICKS(10));
    xSemaphoreTake(done, portMAX_DELAY);
    vSemaphoreDelete(done);
    datagram_t datagram;
    while (xQueueReceive(s_datagrams, &datagram, 0) == pdTRUE) pbuf_free(datagram.packet);
}

static void on_answer(const char *name, const ip_addr_t *address, void *arg)
{
    (void)name;
    size_t peer = (uintptr_t)arg & 0xffU;
    if ((uintptr_t)arg >> 8 != s_answers.tunnel) return;
    s_answers.peers[peer].done = true;
    s_answers.peers[peer].address = address && IP_IS_V4(address) ?
        ip4_addr_get_u32(ip_2_ip4(address)) : 0U;
}

static void start_lookup(size_t peer, const char *host)
{
    ip_addr_t address;
    bool locked = wireguardif_lwip_lock();
    void *token = (void *)((uintptr_t)s_answers.tunnel << 8 | peer);
    s_answers.peers[peer].done = false;
    err_t error = dns_gethostbyname_addrtype(host, &address, on_answer, token,
                                            LWIP_DNS_ADDRTYPE_IPV4);
    if (error != ERR_INPROGRESS) on_answer(host, error == ERR_OK ? &address : NULL, token);
    wireguardif_lwip_unlock(locked);
}

static bool take_answer(size_t peer, uint32_t *address)
{
    bool locked = wireguardif_lwip_lock();
    bool done = s_answers.peers[peer].done;
    *address = s_answers.peers[peer].address;
    s_answers.peers[peer].done = false;
    wireguardif_lwip_unlock(locked);
    return done;
}

static bool is_stale(const peer_state_t *peer, int64_t now)
{
    return !peer->handshake_ms || now - peer->handshake_ms > SESSION_LIFE_MS;
}

/* A peer without a session gets its configured endpoint again, with a new
 * lookup of its name: a server with a changing address is found again. */
static void follow_endpoint(peer_state_t *peer, size_t index, int64_t now)
{
    uint32_t address;
    if (!peer->host[0]) return;
    if (peer->looking_up) {
        if (!take_answer(index, &address)) return;
        peer->looking_up = false;
        peer->unresolved = address == 0U;
        peer->next_lookup_ms = now + (address ? RESOLVE_AGAIN_MS : RESOLVE_RETRY_MS);
        if (address) {
            ip_addr_t endpoint = IPADDR4_INIT(address);
            wireguard_tunnel_connect(index, &endpoint, peer->port);
            peer->connected = true;
        }
    } else if (now >= peer->next_lookup_ms && (!peer->connected || is_stale(peer, now))) {
        peer->looking_up = true;
        start_lookup(index, peer->host);
    }
}

static bool clock_is_set(void)
{
    return time(NULL) >= 1577836800; /* 2020-01-01, as wireguard_tai64n_now(). */
}

static void publish(const jetkvm_wireguard_config_t *active, unsigned applied,
                    const peer_state_t *peers, bool running, bool address_taken,
                    int64_t started_ms, int64_t now)
{
    bool unanswered = false;
    uint16_t port = running ? wireguard_tunnel_port() : 0U;
    wireguard_tunnel_peer_t tunnel[JETKVM_WIREGUARD_PEERS_MAX] = {0};
    for (size_t i = 0; running && i < active->peer_count; ++i)
        (void)wireguard_tunnel_peer(i, &tunnel[i]);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (applied != atomic_load(&s_generation)) {
        xSemaphoreGive(s_mutex);
        return;
    }
    s_status.up = running;
    s_status.listen_port = port;
    s_status.peer_count = running ? active->peer_count : 0U;
    for (size_t i = 0; i < s_status.peer_count; ++i) {
        jetkvm_wireguard_peer_status_t *status = &s_status.peers[i];
        memset(status, 0, sizeof(*status));
        memcpy(status->name, active->peers[i].name, sizeof(status->name));
        memcpy(status->public_key, active->peers[i].public_key, sizeof(status->public_key));
        if (tunnel[i].endpoint && tunnel[i].port) {
            const uint8_t *ip = (const uint8_t *)&tunnel[i].endpoint;
            snprintf(status->endpoint, sizeof(status->endpoint), "%u.%u.%u.%u:%u", ip[0], ip[1],
                     ip[2], ip[3], tunnel[i].port);
        } else {
            memcpy(status->endpoint, active->peers[i].endpoint, sizeof(status->endpoint));
        }
        if (peers[i].unresolved && is_stale(&peers[i], now))
            memcpy(status->unresolved_host, peers[i].host, sizeof(status->unresolved_host));
        status->seconds_since_handshake = peers[i].handshake_ms ?
            (now - peers[i].handshake_ms) / 1000 : -1;
        status->rx_bytes = tunnel[i].rx_bytes;
        status->tx_bytes = tunnel[i].tx_bytes;
        status->unanswered = peers[i].connected && is_stale(&peers[i], now) &&
            now - started_ms > ANSWER_GRACE_MS;
        unanswered |= status->unanswered;
    }
    /* A server takes a handshake only with a later time than the one before. */
    snprintf(s_status.error, sizeof(s_status.error), "%s",
             address_taken ? "The address in the VPN is also the Mini's address in its local network." :
             !running && active->enabled ? "The tunnel could not start. Retrying." :
             unanswered && !clock_is_set() ? "The clock is not set, so the server can refuse the "
                                             "connection. Check the time servers." : "");
    xSemaphoreGive(s_mutex);
}

static void worker(void *arg)
{
    (void)arg;
    jetkvm_wireguard_config_t *active;
    peer_state_t *peers;
    while (!(active = heap_caps_calloc(1, sizeof(*active), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)))
        vTaskDelay(pdMS_TO_TICKS(100));
    while (!(peers = heap_caps_calloc(JETKVM_WIREGUARD_PEERS_MAX, sizeof(*peers),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)))
        vTaskDelay(pdMS_TO_TICKS(100));
    bool running = false, address_taken = false;
    unsigned applied = 0;
    int64_t started_ms = 0, next_start_ms = 0, next_period_ms = 0;
    for (;;) {
        datagram_t datagram;
        if (xQueueReceive(s_datagrams, &datagram, pdMS_TO_TICKS(PERIOD_MS / 4)) == pdTRUE) {
            ip_addr_t from = IPADDR4_INIT(datagram.address);
            wireguard_tunnel_receive(datagram.packet, &from, datagram.port);
        }
        int64_t now = now_ms();
        if (applied != atomic_load(&s_generation)) {
            if (running) {
                vTaskDelay(pdMS_TO_TICKS(REPLY_TIME_MS));
                stop_tunnel();
                running = false;
            }
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            *active = s_config;
            applied = atomic_load(&s_generation);
            bool exit = !active->enabled;
            if (exit) {
                memset(active, 0, sizeof(*active));
                memset(&s_status, 0, sizeof(s_status));
                vQueueDelete(s_datagrams);
                s_datagrams = NULL;
                s_task = NULL;
            }
            xSemaphoreGive(s_mutex);
            if (exit) {
                heap_caps_free(active);
                heap_caps_free(peers);
                vTaskDeleteWithCaps(NULL);
                return;
            }
            next_start_ms = next_period_ms = 0;
        }
        if (!running && now >= next_start_ms) {
            memset(peers, 0, JETKVM_WIREGUARD_PEERS_MAX * sizeof(*peers));
            for (size_t i = 0; i < active->peer_count; ++i)
                if (active->peers[i].endpoint[0])
                    (void)wireguard_split_endpoint(active->peers[i].endpoint, peers[i].host,
                                                   &peers[i].port);
            address_taken = wireguard_tunnel_address_taken(active);
            running = !address_taken && wireguard_tunnel_start(active, on_datagram);
            started_ms = now = now_ms();
            next_start_ms = now + START_RETRY_MS;
            next_period_ms = 0;
            if (running) ESP_LOGI(TAG, "tunnel started, %u peers", (unsigned)active->peer_count);
            else ESP_LOGW(TAG, "tunnel could not start");
        }
        if (now < next_period_ms) continue;
        next_period_ms = now + PERIOD_MS;
        /* tunnel_input.c drops what the local network sends to the tunnel's
         * address, so the tunnel must go when the device gets that address. */
        if (running && wireguard_tunnel_address_taken(active)) {
            stop_tunnel();
            running = false;
            address_taken = true;
            next_start_ms = now + START_RETRY_MS;
            ESP_LOGW(TAG, "tunnel stopped: its address is on the local network");
        }
        for (size_t i = 0; running && i < active->peer_count; ++i) {
            wireguard_tunnel_peer_t state;
            if (wireguard_tunnel_peer(i, &state) && state.has_session)
                peers[i].handshake_ms = now - state.session_age_ms;
            follow_endpoint(&peers[i], i, now);
        }
        wireguard_tunnel_periodic();
        publish(active, applied, peers, running, address_taken, started_ms, now);
    }
}

/* With s_mutex held. */
static bool start_worker(void)
{
    if (s_task) return true;
    s_datagrams = xQueueCreate(DATAGRAMS_MAX, sizeof(datagram_t));
    /* The worker writes no flash, so its stack, which the key exchange needs,
     * is in PSRAM, as that of the Tailscale client's WireGuard task. */
    /* Leave unpinned so FreeRTOS schedules WireGuard crypto on whichever core
     * has headroom: CPU0 during osVideo+osTerminal+osFiles on CPU1, or CPU1
     * during CPU0 SDIO/TLS bursts. */
    if (s_datagrams && xTaskCreatePinnedToCoreWithCaps(worker, "jk_wireguard", 8192, NULL, 4,
            &s_task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) return true;
    if (s_datagrams) vQueueDelete(s_datagrams);
    s_datagrams = NULL;
    s_task = NULL;
    return false;
}

/* ---- Settings ------------------------------------------------------------ */

static size_t stored_size(const jetkvm_wireguard_config_t *config)
{
    return offsetof(jetkvm_wireguard_config_t, peers) + config->peer_count * sizeof(config->peers[0]);
}

static esp_err_t persist(const jetkvm_wireguard_config_t *config)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (error != ESP_OK) return error;
    error = nvs_set_blob(handle, NVS_KEY, config, stored_size(config));
    if (error == ESP_OK) error = nvs_commit(handle);
    nvs_close(handle);
    return error;
}

static bool get_settings(jetkvm_wireguard_config_t *masked, void *ctx)
{
    (void)ctx;
    if (!masked || !s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    *masked = s_config;
    xSemaphoreGive(s_mutex);
    wireguard_config_mask(masked);
    return true;
}

static bool refuse(char *error, const char *text)
{
    snprintf(error, JETKVM_WIREGUARD_ERROR_CAPACITY, "%s", text);
    return false;
}

static bool apply_settings(jetkvm_wireguard_config_t *next, char *error)
{
    if (!wireguard_config_unmask(next, &s_config, error) ||
        !wireguard_config_validate(next, error)) return false;
    char public_key[JETKVM_WIREGUARD_KEY_CAPACITY];
    derive_public_key(next->private_key, public_key);
    for (size_t i = 0; next->enabled && i < next->peer_count; ++i)
        if (!strcmp(next->peers[i].public_key, public_key))
            return refuse(error, "a peer has this device's own public key");
    if (next->enabled && !start_worker()) return refuse(error, "not enough memory for WireGuard");
    /* A worker that this call started finds the old settings then, and ends. */
    if (persist(next) != ESP_OK) return refuse(error, "could not save the WireGuard settings");
    s_config = *next;
    memcpy(s_public_key, public_key, sizeof(s_public_key));
    atomic_fetch_add(&s_generation, 1U);
    /* Until the worker has the new settings, no peer counts as connected. */
    memset(&s_status, 0, sizeof(s_status));
    return true;
}

static bool set_settings(const jetkvm_wireguard_config_t *config, char *error, void *ctx)
{
    (void)ctx;
    if (!s_mutex) return refuse(error, "WireGuard is not available");
    if (config->enabled && wireguard_tunnel_address_taken(config))
        return refuse(error, "the address in the VPN is also the Mini's address in its local network");
    jetkvm_wireguard_config_t *next = heap_caps_malloc(sizeof(*next),
                                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!next) return refuse(error, "not enough memory for WireGuard");
    *next = *config;
    bool applied = false;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        applied = apply_settings(next, error);
        xSemaphoreGive(s_mutex);
    } else {
        refuse(error, "the WireGuard settings are busy");
    }
    memset(next, 0, sizeof(*next));
    heap_caps_free(next);
    return applied;
}

static bool get_status(jetkvm_wireguard_status_t *status, void *ctx)
{
    (void)ctx;
    if (!status || !s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    *status = s_status;
    status->enabled = s_config.enabled;
    memcpy(status->public_key, s_public_key, sizeof(status->public_key));
    xSemaphoreGive(s_mutex);
    return true;
}

static bool parse_config(const char *text, jetkvm_wireguard_config_t *config, bool *ipv6_left_out,
                         char *error, void *ctx)
{
    (void)ctx;
    return wireguard_config_parse(text, config, ipv6_left_out, error);
}

static esp_err_t load(void)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (error != ESP_OK) return error;
    size_t size = sizeof(s_config);
    char reason[JETKVM_WIREGUARD_ERROR_CAPACITY];
    error = nvs_get_blob(handle, NVS_KEY, &s_config, &size);
    nvs_close(handle);
    if (error == ESP_OK && (size < offsetof(jetkvm_wireguard_config_t, peers) ||
                            s_config.peer_count > JETKVM_WIREGUARD_PEERS_MAX ||
                            size != stored_size(&s_config) ||
                            !wireguard_config_validate(&s_config, reason)))
        error = ESP_ERR_INVALID_STATE;
    if (error != ESP_OK) memset(&s_config, 0, sizeof(s_config));
    return error;
}

esp_err_t jetkvm_wireguard_init(void)
{
    if (s_mutex) return ESP_OK;
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;
    esp_err_t loaded = load();
    if (loaded != ESP_OK && loaded != ESP_ERR_NVS_NOT_FOUND)
        ESP_LOGW(TAG, "stored settings are not usable: %s", esp_err_to_name(loaded));
    derive_public_key(s_config.private_key, s_public_key);
    atomic_store(&s_generation, 1U);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_config.enabled && !start_worker())
        snprintf(s_status.error, sizeof(s_status.error), "Not enough memory to start WireGuard.");
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

void jetkvm_wireguard_fill_control_context(jetkvm_wireguard_context_t *context)
{
    if (context) *context = (jetkvm_wireguard_context_t){
        .get_settings = get_settings, .set_settings = set_settings,
        .get_status = get_status, .parse_config = parse_config,
    };
}

bool jetkvm_wireguard_address(uint8_t ipv4[4])
{
    return wireguard_tunnel_address(ipv4);
}
