#include "jetkvm_ethernet_stats.h"
#include "jetkvm_ethernet_selftest.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_netif.h"
#include "lwip/esp_netif_net_stack.h"
#include "lwip/netif.h"
#include "sdkconfig.h"

#if CONFIG_ETH_USE_ESP32_EMAC
#include "esp_eth_driver.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_phy.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "soc/emac_reg.h"
#include "soc/soc.h"
#endif

typedef struct {
    atomic_uint_least32_t netif_input_calls;
    atomic_uint_least32_t pbuf_allocation_failures;
    atomic_uint_least32_t tcpip_enqueue_failures;
    atomic_uint_least32_t netif_down_drops;
    atomic_uint_least32_t invalid_input_drops;
    atomic_uint_least32_t other_input_errors;
    atomic_uint_least32_t emac_rx_task_priority;
    atomic_uint_least32_t lengths[JETKVM_ETHERNET_LENGTH_BUCKETS];
} ethernet_rx_counters_t;

static ethernet_rx_counters_t s_rx;

static size_t length_bucket(size_t len)
{
    static const size_t limits[JETKVM_ETHERNET_LENGTH_BUCKETS - 1] = {
        128, 256, 512, 768, 1024};
    size_t bucket = 0;
    while (bucket < JETKVM_ETHERNET_LENGTH_BUCKETS - 1 && len > limits[bucket]) {
        bucket++;
    }
    return bucket;
}

esp_err_t jetkvm_ethernet_input(void *netif_handle, void *buffer, size_t len,
                                void *l2_buffer)
{
    atomic_fetch_add_explicit(&s_rx.netif_input_calls, 1,
                              memory_order_relaxed);
    atomic_fetch_add_explicit(&s_rx.lengths[length_bucket(len)], 1,
                              memory_order_relaxed);

    const bool invalid = netif_handle == NULL || buffer == NULL;
    const bool interface_up = !invalid &&
        netif_is_up((const struct netif *)netif_handle);
    const esp_err_t result =
        ethernetif_input(netif_handle, buffer, len, l2_buffer);

    if (result == ESP_OK) {
        /* Accepted is derived in the snapshot, avoiding another atomic
         * operation on every successful frame. */
    } else if (invalid) {
        atomic_fetch_add_explicit(&s_rx.invalid_input_drops, 1,
                                  memory_order_relaxed);
    } else if (!interface_up) {
        atomic_fetch_add_explicit(&s_rx.netif_down_drops, 1,
                                  memory_order_relaxed);
    } else if (result == ESP_ERR_NO_MEM) {
        atomic_fetch_add_explicit(&s_rx.pbuf_allocation_failures, 1,
                                  memory_order_relaxed);
    } else if (result == ESP_FAIL) {
        /* With a valid buffer and an up Ethernet interface, ESP-IDF reaches
         * this return only when tcpip_input()/tcpip_inpkt() cannot allocate a
         * message or non-blockingly post it to the tcpip mailbox. */
        atomic_fetch_add_explicit(&s_rx.tcpip_enqueue_failures, 1,
                                  memory_order_relaxed);
    } else {
        atomic_fetch_add_explicit(&s_rx.other_input_errors, 1,
                                  memory_order_relaxed);
    }
    return result;
}

void jetkvm_ethernet_rx_stats_set_task_priority(uint32_t priority)
{
    atomic_store_explicit(&s_rx.emac_rx_task_priority, priority,
                          memory_order_relaxed);
}

void jetkvm_ethernet_rx_stats_snapshot(jetkvm_ethernet_rx_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
#define LOAD_COUNTER(name) \
    stats->name = atomic_load_explicit(&s_rx.name, memory_order_relaxed)
    LOAD_COUNTER(netif_input_calls);
    LOAD_COUNTER(pbuf_allocation_failures);
    LOAD_COUNTER(tcpip_enqueue_failures);
    LOAD_COUNTER(netif_down_drops);
    LOAD_COUNTER(invalid_input_drops);
    LOAD_COUNTER(other_input_errors);
    LOAD_COUNTER(emac_rx_task_priority);
#undef LOAD_COUNTER
    const uint32_t classified_drops = stats->pbuf_allocation_failures +
        stats->tcpip_enqueue_failures + stats->netif_down_drops +
        stats->invalid_input_drops + stats->other_input_errors;
    stats->netif_input_accepted =
        classified_drops <= stats->netif_input_calls ?
            stats->netif_input_calls - classified_drops : 0U;
}

static struct {
    atomic_bool installed;
    atomic_bool up;
    atomic_uint_least32_t speed_mbps;
    atomic_bool full_duplex;
    atomic_uint_least32_t ups;
    atomic_bool limit10;
} s_link;

int jetkvm_ethernet_parse_speed(const char *value)
{
    if (value == NULL) return -1;
    if (strcmp(value, "10") == 0) return 10;
    if (strcmp(value, "auto") == 0) return 0;
    return -1;
}

uint16_t jetkvm_ethernet_advertisement(uint16_t anar, bool limit10)
{
    const uint16_t base100_tx = (1U << 7) | (1U << 8);
    return limit10 ? (uint16_t)(anar & ~base100_tx) : (uint16_t)(anar | base100_tx);
}

static const uint8_t s_phy_addresses[JETKVM_ETHERNET_PHY_REGISTERS] = {0, 1, 2, 3, 4, 5, 6, 20, 30};

/* IP101G data sheet IP101G-DS-R01: RMII mode, status monitor, pin drive and
 * I/O control on page 16; receive counter enable, CRC errors, regulator and
 * RX-to-TX loopback on page 1; packets on page 2; RXC drive on page 4; the
 * counters' read-clear control on page 8; symbol errors on page 11. */
static const uint8_t s_phy_paged[JETKVM_ETHERNET_PHY_PAGED][2] = {
    {16, 16}, {16, 18}, {16, 26}, {16, 27}, {16, 29}, {16, 30}, {1, 17},
    {1, 18}, {1, 22}, {1, 23}, {2, 18}, {4, 22}, {8, 17}, {11, 18}};

#define PHY_PAGE_SELECT 20
/* The IP101 driver reads page 16 at each link poll and selects it itself. */
#define PHY_DRIVER_PAGE 16
#define PHY_RX_COUNTER_ENABLE (1U << 13)

jetkvm_ethernet_link_event_t *jetkvm_ethernet_link_log_add(jetkvm_ethernet_link_log_t *ring, size_t *next,
                                                           const jetkvm_ethernet_link_event_t *event)
{
    jetkvm_ethernet_link_event_t *slot = &ring->events[*next];
    *slot = *event;
    *next = (*next + 1) % JETKVM_ETHERNET_LINK_EVENTS;
    ring->total++;
    if (ring->count < JETKVM_ETHERNET_LINK_EVENTS) ring->count++;
    return slot;
}

void jetkvm_ethernet_link_log_order(const jetkvm_ethernet_link_log_t *ring, size_t next,
                                    jetkvm_ethernet_link_log_t *out)
{
    *out = (jetkvm_ethernet_link_log_t){.total = ring->total, .count = ring->count};
    const size_t first = ring->count < JETKVM_ETHERNET_LINK_EVENTS ? 0 : next;
    for (size_t i = 0; i < ring->count; i++) {
        out->events[i] = ring->events[(first + i) % JETKVM_ETHERNET_LINK_EVENTS];
    }
}

static jetkvm_ethernet_link_log_t s_link_log;
static size_t s_link_log_next;

#if CONFIG_ETH_USE_ESP32_EMAC
static jetkvm_ethernet_phy_t s_phy_read;
static SemaphoreHandle_t s_phy_lock;
static SemaphoreHandle_t s_phy_done;
static esp_timer_handle_t s_phy_timer;
static _Atomic uint32_t s_phy_request, s_phy_answered;

static portMUX_TYPE s_link_log_lock = portMUX_INITIALIZER_UNLOCKED;
static jetkvm_ethernet_link_event_t *s_link_log_pending;
static uint32_t s_link_log_generation;

static bool read_phy_register(void *eth, uint32_t reg, uint16_t *value)
{
    uint32_t raw = 0;
    esp_eth_phy_reg_rw_data_t request = {.reg_addr = reg, .reg_value_p = &raw};
    const bool ok = esp_eth_ioctl(eth, ETH_CMD_READ_PHY_REG, &request) == ESP_OK;
    *value = (uint16_t)raw;
    return ok;
}

static bool write_phy_register(void *eth, uint32_t reg, uint32_t value)
{
    esp_eth_phy_reg_rw_data_t request = {.reg_addr = reg, .reg_value_p = &value};
    return esp_eth_ioctl(eth, ETH_CMD_WRITE_PHY_REG, &request) == ESP_OK;
}

static void read_phy_on_timer_task(void *arg)
{
    const uint32_t request = atomic_load(&s_phy_request);
    for (size_t i = 0; i < JETKVM_ETHERNET_PHY_REGISTERS; i++) {
        s_phy_read.registers[i].valid = read_phy_register(arg, s_phy_addresses[i], &s_phy_read.registers[i].value);
    }
    s_phy_read.status_again.valid = read_phy_register(arg, 1, &s_phy_read.status_again.value);
    for (size_t i = 0; i < JETKVM_ETHERNET_PHY_PAGED; i++) {
        s_phy_read.paged[i].valid = write_phy_register(arg, PHY_PAGE_SELECT, s_phy_paged[i][0]) &&
                                    read_phy_register(arg, s_phy_paged[i][1], &s_phy_read.paged[i].value);
    }
    (void)write_phy_register(arg, PHY_PAGE_SELECT, PHY_DRIVER_PAGE);
    atomic_store(&s_phy_answered, request);
    xSemaphoreGive(s_phy_done);
}

static void enable_phy_counters_on_timer_task(void *arg)
{
    uint16_t control = 0;
    if (write_phy_register(arg, PHY_PAGE_SELECT, 1) && read_phy_register(arg, 17, &control)) {
        (void)write_phy_register(arg, 17, control | PHY_RX_COUNTER_ENABLE);
    }
    (void)write_phy_register(arg, PHY_PAGE_SELECT, PHY_DRIVER_PAGE);
}

static void read_link_event_on_timer_task(void *arg)
{
    portENTER_CRITICAL(&s_link_log_lock);
    const bool pending = s_link_log_pending != NULL;
    const uint32_t generation = s_link_log_generation;
    portEXIT_CRITICAL(&s_link_log_lock);
    if (!pending) return;
    jetkvm_ethernet_link_event_t regs = {0};
    regs.registers_valid = read_phy_register(arg, 0, &regs.bmcr) && read_phy_register(arg, 1, &regs.bmsr) &&
                           read_phy_register(arg, 4, &regs.advertised) &&
                           read_phy_register(arg, 5, &regs.partner) && read_phy_register(arg, 6, &regs.expansion) &&
                           write_phy_register(arg, PHY_PAGE_SELECT, PHY_DRIVER_PAGE) &&
                           read_phy_register(arg, 18, &regs.monitor);
    portENTER_CRITICAL(&s_link_log_lock);
    /* A newer link change started its own read; these values may predate it. */
    jetkvm_ethernet_link_event_t *slot = generation == s_link_log_generation ? s_link_log_pending : NULL;
    if (slot != NULL) {
        s_link_log_pending = NULL;
        slot->registers_valid = regs.registers_valid;
        slot->bmcr = regs.bmcr;
        slot->bmsr = regs.bmsr;
        slot->advertised = regs.advertised;
        slot->partner = regs.partner;
        slot->expansion = regs.expansion;
        slot->monitor = regs.monitor;
    }
    portEXIT_CRITICAL(&s_link_log_lock);
}

static esp_eth_handle_t s_eth;
static esp_eth_phy_t *s_phy;
static esp_timer_handle_t s_limit_timer;
static esp_timer_handle_t s_link_event_timer;
static atomic_bool s_limit_requested;

static bool write_phy(uint32_t reg, uint32_t value)
{
    esp_eth_phy_reg_rw_data_t request = {.reg_addr = reg, .reg_value_p = &value};
    return esp_eth_ioctl(s_eth, ETH_CMD_WRITE_PHY_REG, &request) == ESP_OK;
}

static void apply_limit_on_timer_task(void *arg)
{
    (void)arg;
    bool limit10 = atomic_load(&s_limit_requested);
    uint32_t anar = 0, bmcr = 0;
    esp_eth_phy_reg_rw_data_t anar_read = {.reg_addr = 4, .reg_value_p = &anar};
    esp_eth_phy_reg_rw_data_t bmcr_read = {.reg_addr = 0, .reg_value_p = &bmcr};
    if (esp_eth_ioctl(s_eth, ETH_CMD_READ_PHY_REG, &anar_read) != ESP_OK ||
        !write_phy(4, jetkvm_ethernet_advertisement((uint16_t)anar, limit10)) ||
        esp_eth_ioctl(s_eth, ETH_CMD_READ_PHY_REG, &bmcr_read) != ESP_OK ||
        !write_phy(0, bmcr | (1U << 9))) return;
    atomic_store(&s_link.limit10, limit10);
    /* The link poll reports a change only against the link state it last
     * reported, so a renegotiation that ends between two polls would keep
     * the old speed. Marking the link down makes the next poll report it. */
    s_phy->set_link(s_phy, ETH_LINK_DOWN);
}

static void create_phy_reader(void *eth_handle, void *phy)
{
    s_eth = eth_handle;
    s_phy = phy;
    s_phy_lock = xSemaphoreCreateMutex();
    s_phy_done = xSemaphoreCreateBinary();
    const esp_timer_create_args_t args = {
        .callback = read_phy_on_timer_task, .arg = eth_handle, .name = "eth_phy_diag"};
    const esp_timer_create_args_t limit_args = {.callback = apply_limit_on_timer_task, .name = "eth_limit"};
    if (s_phy_lock == NULL || s_phy_done == NULL || esp_timer_create(&args, &s_phy_timer) != ESP_OK) {
        s_phy_timer = NULL;
    }
    if (esp_timer_create(&limit_args, &s_limit_timer) != ESP_OK) s_limit_timer = NULL;
    const esp_timer_create_args_t event_args = {
        .callback = read_link_event_on_timer_task, .arg = eth_handle, .name = "eth_link_log"};
    if (esp_timer_create(&event_args, &s_link_event_timer) != ESP_OK) s_link_event_timer = NULL;
    const esp_timer_create_args_t counter_args = {
        .callback = enable_phy_counters_on_timer_task, .arg = eth_handle, .name = "eth_phy_count"};
    esp_timer_handle_t counters = NULL;
    if (esp_timer_create(&counter_args, &counters) == ESP_OK) (void)esp_timer_start_once(counters, 0);
}
#endif

esp_err_t jetkvm_ethernet_request_limit(bool limit10)
{
#if CONFIG_ETH_USE_ESP32_EMAC
    if (!atomic_load_explicit(&s_link.installed, memory_order_acquire)) return ESP_ERR_NOT_SUPPORTED;
    if (s_limit_timer == NULL) return ESP_FAIL;
    if (jetkvm_ethernet_selftest_running()) return ESP_ERR_INVALID_STATE;
    atomic_store(&s_limit_requested, limit10);
    (void)esp_timer_stop(s_limit_timer);
    /* The HTTP answer must leave before the link drops for renegotiation. */
    return esp_timer_start_once(s_limit_timer, 500 * 1000);
#else
    (void)limit10;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

void jetkvm_ethernet_set_installed(void *eth_handle, void *phy)
{
#if CONFIG_ETH_USE_ESP32_EMAC
    create_phy_reader(eth_handle, phy);
#else
    (void)eth_handle;
    (void)phy;
#endif
    atomic_store_explicit(&s_link.installed, true, memory_order_release);
}

void jetkvm_ethernet_set_link(bool up, uint32_t speed_mbps, bool full_duplex)
{
#if CONFIG_ETH_USE_ESP32_EMAC
    const jetkvm_ethernet_link_event_t event = {
        .uptime_ms = (uint32_t)(esp_timer_get_time() / 1000),
        .up = up,
        .speed_mbps = (uint16_t)speed_mbps,
        .full_duplex = full_duplex,
        .during_test = jetkvm_ethernet_selftest_running(),
    };
    portENTER_CRITICAL(&s_link_log_lock);
    s_link_log_pending = jetkvm_ethernet_link_log_add(&s_link_log, &s_link_log_next, &event);
    s_link_log_generation++;
    portEXIT_CRITICAL(&s_link_log_lock);
    if (s_link_event_timer != NULL) {
        (void)esp_timer_stop(s_link_event_timer);
        (void)esp_timer_start_once(s_link_event_timer, 0);
    }
#endif
    if (up) {
        atomic_store_explicit(&s_link.speed_mbps, speed_mbps, memory_order_relaxed);
        atomic_store_explicit(&s_link.full_duplex, full_duplex, memory_order_relaxed);
        atomic_fetch_add_explicit(&s_link.ups, 1, memory_order_relaxed);
    }
    atomic_store_explicit(&s_link.up, up, memory_order_relaxed);
}

#if CONFIG_ETH_USE_ESP32_EMAC
/* The MMC block of the DWC GMAC; the P4 register headers do not list it, so
 * it is read only when HWFEATURE says the core has it. */
#define EMAC_HWFEATURE_MMC (1U << 11)
#define MMC_REG(offset) REG_READ(DR_REG_EMAC_BASE + (offset))

static portMUX_TYPE s_drop_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_missed, s_overflows;

/* Clear on read: the counts live here between reads. Bits 16 and 28 say
 * that the 16-bit and 11-bit counters wrapped to 0. Call with s_drop_lock. */
static uint32_t take_drop_register(void)
{
    const uint32_t value = REG_READ(EMAC_MISSEDFRAMEANDBUFFEROVERFLOWCOUNTER_REG);
    s_missed += (value & 0xFFFFU) + ((value >> 16) & 1U) * 0x10000U;
    s_overflows += ((value >> 17) & 0x7FFU) + ((value >> 28) & 1U) * 0x800U;
    return value;
}

static void read_emac(jetkvm_ethernet_receive_t *receive)
{
    portENTER_CRITICAL(&s_drop_lock);
    (void)take_drop_register();
    receive->missed_no_descriptor = s_missed;
    receive->fifo_overflows = s_overflows;
    portEXIT_CRITICAL(&s_drop_lock);

    receive->hw_feature = REG_READ(EMAC_HWFEATURE_REG);
    receive->mmc = (receive->hw_feature & EMAC_HWFEATURE_MMC) != 0;
    if (receive->mmc) {
        receive->mmc_frames = MMC_REG(0x180);
        receive->mmc_crc_errors = MMC_REG(0x194);
        receive->mmc_alignment_errors = MMC_REG(0x198);
        receive->mmc_runt_frames = MMC_REG(0x19C);
        receive->mmc_jabber_frames = MMC_REG(0x1A0);
        receive->mmc_undersize_frames = MMC_REG(0x1A4);
        receive->mmc_oversize_frames = MMC_REG(0x1A8);
        for (size_t i = 0; i < JETKVM_ETHERNET_MMC_LENGTH_BUCKETS; i++) {
            receive->mmc_lengths[i] = MMC_REG(0x1AC + 4 * i);
        }
        receive->mmc_length_errors = MMC_REG(0x1C8);
        receive->mmc_fifo_overflows = MMC_REG(0x1D4);
        receive->mmc_watchdog_errors = MMC_REG(0x1DC);
        receive->mmc_receive_errors = MMC_REG(0x1E0);
    }

    /* The share only holds counts the driver had already made, so reading
     * it first keeps each difference from wrapping. */
    jetkvm_ethernet_receive_t test = {0};
    jetkvm_ethernet_selftest_receive_share(&test);
    eth_esp32_emac_rx_counters_t driver;
    esp_eth_mac_esp32_get_rx_counters(&driver);
    receive->error_frames = driver.error_frames;
    receive->crc_errors = driver.crc_errors;
    receive->receive_errors = driver.receive_errors;
    receive->overflow_errors = driver.overflow_errors;
    receive->descriptor_errors = driver.descriptor_errors;
    receive->watchdog_timeouts = driver.watchdog_timeouts;
    receive->late_collisions = driver.late_collisions;
    receive->dribble_errors = driver.dribble_errors;
    receive->last_error_status = driver.last_error_status;
    receive->last_error_length = driver.last_error_length;
    receive->no_buffer_drops = driver.no_buffer_drops;
    receive->truncated_frames = driver.truncated_frames;
    receive->copy_errors = driver.copy_errors;
    receive->error_frames -= test.error_frames;
    receive->crc_errors -= test.crc_errors;
    receive->receive_errors -= test.receive_errors;
    receive->overflow_errors -= test.overflow_errors;
    receive->descriptor_errors -= test.descriptor_errors;
    receive->watchdog_timeouts -= test.watchdog_timeouts;
    receive->late_collisions -= test.late_collisions;
    receive->dribble_errors -= test.dribble_errors;
}
#endif

uint32_t jetkvm_ethernet_take_emac_drop_register(void)
{
#if CONFIG_ETH_USE_ESP32_EMAC
    portENTER_CRITICAL(&s_drop_lock);
    const uint32_t value = take_drop_register();
    portEXIT_CRITICAL(&s_drop_lock);
    return value;
#else
    return 0;
#endif
}

void jetkvm_ethernet_link_log_snapshot(jetkvm_ethernet_link_log_t *log)
{
#if CONFIG_ETH_USE_ESP32_EMAC
    portENTER_CRITICAL(&s_link_log_lock);
    jetkvm_ethernet_link_log_order(&s_link_log, s_link_log_next, log);
    portEXIT_CRITICAL(&s_link_log_lock);
#else
    jetkvm_ethernet_link_log_order(&s_link_log, s_link_log_next, log);
#endif
}

void jetkvm_ethernet_transmit_snapshot(jetkvm_ethernet_transmit_t *transmit)
{
    *transmit = (jetkvm_ethernet_transmit_t){0};
#if CONFIG_ETH_USE_ESP32_EMAC
    if (!atomic_load_explicit(&s_link.installed, memory_order_acquire)) return;
    jetkvm_ethernet_transmit_t test;
    jetkvm_ethernet_selftest_transmit_share(&test);
    eth_esp32_emac_tx_counters_t driver;
    esp_eth_mac_esp32_get_tx_counters(&driver);
    *transmit = (jetkvm_ethernet_transmit_t){
        .error_frames = driver.error_frames - test.error_frames,
        .underflows = driver.underflows - test.underflows,
        .late_collisions = driver.late_collisions - test.late_collisions,
        .excessive_collisions = driver.excessive_collisions - test.excessive_collisions,
        .collisions = driver.collisions - test.collisions,
        .no_carrier = driver.no_carrier - test.no_carrier,
        .loss_of_carrier = driver.loss_of_carrier - test.loss_of_carrier,
        .deferred = driver.deferred - test.deferred,
        .excessive_deferral = driver.excessive_deferral - test.excessive_deferral,
        .jabber_timeouts = driver.jabber_timeouts - test.jabber_timeouts,
        .flushed = driver.flushed - test.flushed,
    };
#endif
}

void jetkvm_ethernet_receive_snapshot(jetkvm_ethernet_receive_t *receive)
{
    *receive = (jetkvm_ethernet_receive_t){0};
    receive->installed = atomic_load_explicit(&s_link.installed, memory_order_acquire);
    receive->link_up = atomic_load_explicit(&s_link.up, memory_order_relaxed);
    receive->link_speed_mbps = atomic_load_explicit(&s_link.speed_mbps, memory_order_relaxed);
    receive->link_full_duplex = atomic_load_explicit(&s_link.full_duplex, memory_order_relaxed);
    receive->link_ups = atomic_load_explicit(&s_link.ups, memory_order_relaxed);
    receive->link_limit10 = atomic_load(&s_link.limit10);
    for (size_t i = 0; i < JETKVM_ETHERNET_LENGTH_BUCKETS; i++) {
        receive->lengths[i] = atomic_load_explicit(&s_rx.lengths[i], memory_order_relaxed);
    }
#if CONFIG_ETH_USE_ESP32_EMAC
    /* The driver install enables the EMAC's clock. */
    if (receive->installed) {
        read_emac(receive);
    }
#endif
}

void jetkvm_ethernet_read_phy(jetkvm_ethernet_phy_t *phy)
{
    for (size_t i = 0; i < JETKVM_ETHERNET_PHY_REGISTERS; i++) {
        phy->registers[i] = (jetkvm_ethernet_phy_register_t){.address = s_phy_addresses[i]};
    }
    phy->status_again = (jetkvm_ethernet_phy_register_t){.address = 1};
    for (size_t i = 0; i < JETKVM_ETHERNET_PHY_PAGED; i++) {
        phy->paged[i] = (jetkvm_ethernet_phy_paged_t){.page = s_phy_paged[i][0], .address = s_phy_paged[i][1]};
    }
#if CONFIG_ETH_USE_ESP32_EMAC
    if (s_phy_timer == NULL || xSemaphoreTake(s_phy_lock, pdMS_TO_TICKS(500)) != pdTRUE) return;
    (void)xSemaphoreTake(s_phy_done, 0);
    const uint32_t request = atomic_fetch_add(&s_phy_request, 1) + 1;
    bool answered = false;
    if (esp_timer_start_once(s_phy_timer, 0) == ESP_OK) {
        /* A read that timed out earlier can still give the semaphore once. */
        for (int i = 0; i < 2 && !answered; i++) {
            answered = xSemaphoreTake(s_phy_done, pdMS_TO_TICKS(200)) == pdTRUE &&
                       atomic_load(&s_phy_answered) == request;
        }
    }
    if (answered) {
        for (size_t i = 0; i < JETKVM_ETHERNET_PHY_REGISTERS; i++) {
            phy->registers[i].valid = s_phy_read.registers[i].valid;
            phy->registers[i].value = s_phy_read.registers[i].value;
        }
        phy->status_again.valid = s_phy_read.status_again.valid;
        phy->status_again.value = s_phy_read.status_again.value;
        for (size_t i = 0; i < JETKVM_ETHERNET_PHY_PAGED; i++) {
            phy->paged[i].valid = s_phy_read.paged[i].valid;
            phy->paged[i].value = s_phy_read.paged[i].value;
        }
    }
    xSemaphoreGive(s_phy_lock);
#endif
}
