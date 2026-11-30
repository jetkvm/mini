#include "jetkvm_mdns.h"
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "esp_attr.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mdns.h"

static const char *TAG = "jetkvm_mdns";
static SemaphoreHandle_t s_lock;
static EXT_RAM_BSS_ATTR jetkvm_mdns_device_t s_device;
static EXT_RAM_BSS_ATTR jetkvm_mdns_plan_t s_running;
static bool s_started;
/* The name the responder answers to now. espressif/mdns renames itself when
 * another host on the link has the name. The responder's task writes it while
 * a setter holds s_lock and waits for that task, so it has its own lock. */
static portMUX_TYPE s_hostname_lock = portMUX_INITIALIZER_UNLOCKED;
static char s_hostname[MDNS_NAME_BUF_LEN];

static void set_hostname(const char *hostname)
{
    char name[sizeof(s_hostname)];
    snprintf(name, sizeof(name), "%s", hostname ? hostname : "");
    portENTER_CRITICAL(&s_hostname_lock);
    memcpy(s_hostname, name, sizeof(s_hostname));
    portEXIT_CRITICAL(&s_hostname_lock);
}

static void hostname_changed(const char *hostname, void *arg)
{
    (void)arg;
    set_hostname(hostname);
}

/* espressif/mdns answers over IPv6, and with AAAA records, on an interface
 * from the moment it gets an IPv6 address (its handler of IP_EVENT_GOT_IP6).
 * "ipv4_only" turns that off again. This handler is registered after
 * mdns_init(), so it runs after that one and its request is the later one in
 * the responder's queue. */
static atomic_bool s_ipv4_only;
static esp_err_t keep_ipv6_out(esp_netif_t *netif)
{
    return netif ? mdns_netif_action(netif, MDNS_EVENT_DISABLE_IP6) : ESP_OK;
}
static void got_ipv6(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;
    if (!data || !atomic_load(&s_ipv4_only)) return;
    esp_err_t err = keep_ipv6_out(((const ip_event_got_ip6_t *)data)->esp_netif);
    if (err != ESP_OK) ESP_LOGW(TAG, "mDNS IPv6 not turned off for a new address: %s", esp_err_to_name(err));
}
/* For the interfaces that have an IPv6 address already. An error means that
 * an interface can still answer over IPv6, so the caller must not record
 * "ipv4_only" as running. */
static esp_err_t apply_families(bool ipv4_only)
{
    atomic_store(&s_ipv4_only, ipv4_only);
    if (!ipv4_only) return ESP_OK;
    esp_err_t err = keep_ipv6_out(esp_netif_get_handle_from_ifkey("ETH_DEF"));
    if (err == ESP_OK) err = keep_ipv6_out(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"));
    /* The Wi-Fi board's own network; the interface exists after the first
     * start of access point mode. */
    if (err == ESP_OK) err = keep_ipv6_out(esp_netif_get_handle_from_ifkey("WIFI_AP_DEF"));
    return err;
}

static void stop_responder(void)
{
    (void)esp_event_handler_unregister(IP_EVENT, IP_EVENT_GOT_IP6, got_ipv6);
    mdns_free();
    set_hostname(NULL);
}

/* espressif/mdns puts each item in front of its list and sends the list from
 * the front, so the items go in in reverse to leave in the plan's order. */
static void txt_items(const jetkvm_mdns_plan_t *plan, mdns_txt_item_t items[JETKVM_MDNS_TXT_COUNT])
{
    for (size_t i = 0; i < JETKVM_MDNS_TXT_COUNT; ++i) {
        const jetkvm_mdns_txt_t *txt = &plan->txt[JETKVM_MDNS_TXT_COUNT - 1 - i];
        items[i] = (mdns_txt_item_t){.key = txt->key, .value = txt->value};
    }
}

static esp_err_t start_responder(const jetkvm_mdns_plan_t *plan)
{
    mdns_txt_item_t items[JETKVM_MDNS_TXT_COUNT];
    txt_items(plan, items);
    esp_err_t err = mdns_init();
    /* mdns_free() removes the callback. */
    if (err == ESP_OK) err = mdns_register_hostname_changed_callback(hostname_changed, NULL);
    if (err == ESP_OK) err = mdns_hostname_set(plan->hostname);
    if (err == ESP_OK) err = mdns_service_add(plan->instance, JETKVM_MDNS_SERVICE_TYPE,
                                              JETKVM_MDNS_SERVICE_PROTO, plan->port,
                                              items, JETKVM_MDNS_TXT_COUNT);
    /* The policy first: got_ipv6 reads it from the moment it is registered,
     * and after an "ipv4_only" responder it would still read true. */
    atomic_store(&s_ipv4_only, plan->ipv4_only);
    if (err == ESP_OK) err = esp_event_handler_register(IP_EVENT, IP_EVENT_GOT_IP6, got_ipv6, NULL);
    if (err == ESP_OK) err = apply_families(plan->ipv4_only);
    if (err != ESP_OK) stop_responder();
    return err;
}

static esp_err_t update_responder(const jetkvm_mdns_plan_t *plan, unsigned changes)
{
    esp_err_t err = ESP_OK;
    if (changes & JETKVM_MDNS_HOSTNAME) {
        err = mdns_hostname_set(plan->hostname);
        if (err == ESP_OK) err = mdns_service_instance_name_set(JETKVM_MDNS_SERVICE_TYPE,
                                                                JETKVM_MDNS_SERVICE_PROTO, plan->instance);
    }
    if (err == ESP_OK && (changes & JETKVM_MDNS_PORT)) {
        err = mdns_service_port_set(JETKVM_MDNS_SERVICE_TYPE, JETKVM_MDNS_SERVICE_PROTO, plan->port);
    }
    if (err == ESP_OK && (changes & JETKVM_MDNS_TXT)) {
        /* espressif/mdns announces the new TXT record with the cache-flush
         * bit, so browsers see setup=true at once (upstream's UpdateTXT). */
        mdns_txt_item_t items[JETKVM_MDNS_TXT_COUNT];
        txt_items(plan, items);
        err = mdns_service_txt_set(JETKVM_MDNS_SERVICE_TYPE, JETKVM_MDNS_SERVICE_PROTO,
                                   items, JETKVM_MDNS_TXT_COUNT);
    }
    if (err == ESP_OK && (changes & JETKVM_MDNS_FAMILIES)) err = apply_families(plan->ipv4_only);
    return err;
}

/* Caller holds s_lock. */
static void apply(void)
{
    if (!s_started) return;
    jetkvm_mdns_plan_t wanted;
    jetkvm_mdns_plan(&s_device, &wanted);
    unsigned changes = jetkvm_mdns_changes(&s_running, &wanted);
    if (!changes) return;
    if (changes & JETKVM_MDNS_STOP) {
        stop_responder();
        memset(&s_running, 0, sizeof(s_running));
        ESP_LOGI(TAG, "mDNS responder stopped");
        return;
    }
    esp_err_t err = ESP_OK;
    if (changes & JETKVM_MDNS_START) {
        err = start_responder(&wanted);
    } else if ((changes & JETKVM_MDNS_FAMILIES) && !wanted.ipv4_only) {
        /* IPv6 comes back as it came at first: a new responder takes the
         * interfaces with the addresses that they have. */
        stop_responder();
        err = start_responder(&wanted);
    } else if (update_responder(&wanted, changes) != ESP_OK) {
        /* Start over rather than leave a half-updated advertisement. */
        stop_responder();
        err = start_responder(&wanted);
    }
    if (err != ESP_OK) {
        memset(&s_running, 0, sizeof(s_running));
        ESP_LOGW(TAG, "mDNS responder unavailable: %s", esp_err_to_name(err));
        return;
    }
    s_running = wanted;
    ESP_LOGI(TAG, "mDNS: %s.local, %s.%s port %u, setup=%s", wanted.hostname,
             JETKVM_MDNS_SERVICE_TYPE, JETKVM_MDNS_SERVICE_PROTO, wanted.port, wanted.txt[1].value);
}

void jetkvm_mdns_init(const char *device_id, const char *version, uint16_t http_port)
{
    if (s_lock) return;
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        ESP_LOGW(TAG, "mDNS responder unavailable: no memory");
        return;
    }
    snprintf(s_device.device_id, sizeof(s_device.device_id), "%s", device_id ? device_id : "");
    snprintf(s_device.version, sizeof(s_device.version), "%s", version ? version : "");
    s_device.http_port = http_port;
}

size_t jetkvm_mdns_get_hostname(char *hostname, size_t capacity)
{
    if (!hostname || !capacity) return 0;
    char name[sizeof(s_hostname)];
    portENTER_CRITICAL(&s_hostname_lock);
    memcpy(name, s_hostname, sizeof(name));
    portEXIT_CRITICAL(&s_hostname_lock);
    size_t length = (size_t)snprintf(hostname, capacity, "%s", name);
    return length < capacity ? length : capacity - 1;
}

void jetkvm_mdns_set_network(const char *hostname, uint8_t mode)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_device.hostname, sizeof(s_device.hostname), "%s", hostname ? hostname : "");
    s_device.mode = mode;
    apply();
    xSemaphoreGive(s_lock);
}

void jetkvm_mdns_set_setup(bool setup)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_device.setup = setup;
    apply();
    xSemaphoreGive(s_lock);
}

void jetkvm_mdns_set_https_port(uint16_t port)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_device.https_port = port;
    apply();
    xSemaphoreGive(s_lock);
}

void jetkvm_mdns_start(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_started = true;
    apply();
    xSemaphoreGive(s_lock);
}
