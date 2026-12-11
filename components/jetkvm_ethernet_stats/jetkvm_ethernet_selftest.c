#include "jetkvm_ethernet_selftest.h"

#include <math.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_ETH_USE_ESP32_EMAC
#include <stdatomic.h>

#include "esp_eth_driver.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_phy.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/emac_hal.h"
#include "jetkvm_ethernet_probe.h"
#include "jetkvm_ethernet_stats.h"
#endif

const uint16_t jetkvm_selftest_sizes[JETKVM_SELFTEST_SIZES] = {64, 128, 256, 512, 768, 1024, 1280, 1514};
const uint8_t jetkvm_selftest_speeds[JETKVM_SELFTEST_SPEEDS] = {100, 10};

static const uint8_t s_magic[4] = {'J', 'K', 'L', 'B'};

static uint8_t pattern(size_t k, uint32_t seq)
{
    return (uint8_t)(k * 167U + seq * 29U + (k >> 7));
}

void jetkvm_selftest_frame(uint8_t *frame, size_t len, const uint8_t mac[6], uint16_t run, uint32_t seq)
{
    memcpy(frame, mac, 6);
    memcpy(frame + 6, mac, 6);
    /* IEEE 802 local experimental EtherType. */
    frame[12] = 0x88;
    frame[13] = 0xB5;
    memcpy(frame + 14, s_magic, sizeof(s_magic));
    frame[18] = (uint8_t)(run >> 8);
    frame[19] = (uint8_t)run;
    frame[20] = (uint8_t)(len >> 8);
    frame[21] = (uint8_t)len;
    for (int i = 0; i < 4; i++) frame[22 + i] = (uint8_t)(seq >> (24 - 8 * i));
    for (size_t k = JETKVM_SELFTEST_HEADER; k < len; k++) frame[k] = pattern(k, seq);
}

jetkvm_selftest_kind_t jetkvm_selftest_classify(const uint8_t *frame, size_t len, uint16_t run, uint32_t *seq)
{
    if (len < JETKVM_SELFTEST_HEADER || frame[12] != 0x88 || frame[13] != 0xB5 ||
        memcmp(frame + 14, s_magic, sizeof(s_magic)) != 0 ||
        (uint16_t)(frame[18] << 8 | frame[19]) != run) return JETKVM_SELFTEST_FOREIGN;
    *seq = (uint32_t)frame[22] << 24 | (uint32_t)frame[23] << 16 | (uint32_t)frame[24] << 8 | frame[25];
    if ((size_t)(frame[20] << 8 | frame[21]) != len) return JETKVM_SELFTEST_WRONG;
    for (size_t k = JETKVM_SELFTEST_HEADER; k < len; k++) {
        if (frame[k] != pattern(k, *seq)) return JETKVM_SELFTEST_WRONG;
    }
    return JETKVM_SELFTEST_INTACT;
}

double jetkvm_selftest_burst_period(const int64_t *ts_ns, uint32_t mask, size_t count, double nominal_ns)
{
    if (count < 2 || count > 32) return 0;
    /* A gap counts only between two timestamped neighbours that left back to
     * back: 40 ns timestamp steps plus 0.2 % of clock offset. A sender stall
     * makes a longer gap, which is skipped instead of failing the burst. */
    const double tolerance = nominal_ns * 0.002 + 80.0;
    double sum = 0;
    size_t gaps = 0;
    for (size_t i = 1; i < count; i++) {
        if (!(mask & (1U << i)) || !(mask & (1U << (i - 1)))) continue;
        const double gap = (double)(ts_ns[i] - ts_ns[i - 1]);
        if (fabs(gap - nominal_ns) > tolerance) continue;
        sum += gap;
        gaps++;
    }
    return gaps * 2 >= count ? sum / (double)gaps : 0;
}

bool jetkvm_selftest_clock_sample(double period_large_ns, double period_small_ns, size_t large, size_t small,
                                  double nominal_byte_ns, double *ppm, double *overhead_bytes)
{
    if (large <= small || period_large_ns <= 0 || period_small_ns <= 0) return false;
    const double byte_ns = (period_large_ns - period_small_ns) / (double)(large - small);
    if (byte_ns <= 0) return false;
    *ppm = (nominal_byte_ns / byte_ns - 1.0) * 1e6;
    *overhead_bytes = period_large_ns / byte_ns - (double)large;
    return true;
}

void jetkvm_selftest_summarize(const double *ppm, const double *overhead_bytes, size_t count,
                               jetkvm_selftest_clock_t *clock)
{
    *clock = (jetkvm_selftest_clock_t){.samples = (uint32_t)count};
    if (count == 0) return;
    for (size_t i = 0; i < count; i++) {
        clock->ppm += ppm[i] / (double)count;
        clock->overhead_bytes += overhead_bytes[i] / (double)count;
    }
    if (count < 2) return;
    double sum = 0;
    for (size_t i = 0; i < count; i++) sum += (ppm[i] - clock->ppm) * (ppm[i] - clock->ppm);
    clock->spread_ppm = sqrt(sum / (double)(count - 1));
}

#if CONFIG_ETH_USE_ESP32_EMAC
#if CONFIG_ESP_NETIF_L2_TAP
#error "The self-test input path replaces the glue's input without the L2 TAP filter"
#endif

static const char *TAG = "eth_selftest";

#define CLOCK_SAMPLES 32
#define CLOCK_LARGE 1514
#define CLOCK_SMALL 514
#define BURSTS_PER_SIZE 16
#define WATCHDOG_US (60 * 1000 * 1000)
#define BMCR_LOOPBACK (1U << 14)
#define BMCR_SPEED_100 (1U << 13)
#define BMCR_AUTONEG (1U << 12)
#define BMCR_RESTART_AUTONEG (1U << 9)
#define BMCR_FULL_DUPLEX (1U << 8)
#define BMCR_POWER_DOWN (1U << 11)
#define BMSR_LINK (1U << 2)

static esp_eth_handle_t s_eth;
static esp_eth_mac_t *s_mac;
static esp_eth_phy_t *s_phy;
static uint8_t s_mac_address[6];

static SemaphoreHandle_t s_result_lock;
static jetkvm_selftest_result_t s_result;
static atomic_bool s_running;

static esp_timer_handle_t s_call_timer;
static esp_timer_handle_t s_watchdog;
static SemaphoreHandle_t s_call_done;
static void (*s_call_fn)(void);
static bool s_call_ok;

static esp_err_t (*s_saved_get_link)(esp_eth_phy_t *phy);
static uint32_t s_saved_bmcr, s_saved_anar;
static atomic_bool s_restore_needed;
static atomic_bool s_aborted;
static size_t s_speed_index;
static int32_t s_skew_ppm;

static atomic_bool s_capturing;
static uint16_t s_run;
static TaskHandle_t s_task;
static uint8_t *s_frames;
static _Atomic uint32_t s_burst_base, s_burst_target, s_burst_seen, s_burst_intact, s_burst_wrong, s_burst_mask;
static int64_t s_burst_ts[JETKVM_SELFTEST_BURST];
static _Atomic uint32_t s_other_frames;

static esp_err_t selftest_input(esp_eth_handle_t eth, uint8_t *buffer, uint32_t length, void *priv, void *info)
{
    (void)eth;
    if (!atomic_load_explicit(&s_capturing, memory_order_acquire)) {
        jetkvm_ethernet_probe_count_good(buffer, length);
        return esp_netif_receive((esp_netif_t *)priv, buffer, length, NULL);
    }
    uint32_t seq = 0;
    const jetkvm_selftest_kind_t kind = jetkvm_selftest_classify(buffer, length, s_run, &seq);
    const uint32_t index = seq - atomic_load(&s_burst_base);
    if (kind == JETKVM_SELFTEST_FOREIGN || index >= JETKVM_SELFTEST_BURST) {
        atomic_fetch_add(&s_other_frames, 1);
    } else {
        if (kind == JETKVM_SELFTEST_INTACT) {
            const eth_mac_time_t *ts = info;
            if (ts != NULL && (ts->seconds != 0 || ts->nanoseconds != 0)) {
                s_burst_ts[index] = (int64_t)ts->seconds * 1000000000LL + ts->nanoseconds;
                atomic_fetch_or(&s_burst_mask, 1U << index);
            }
            atomic_fetch_add(&s_burst_intact, 1);
        } else {
            atomic_fetch_add(&s_burst_wrong, 1);
        }
        if (atomic_fetch_add(&s_burst_seen, 1) + 1 == atomic_load(&s_burst_target) && s_task != NULL) {
            xTaskNotifyGive(s_task);
        }
    }
    free(buffer);
    return ESP_OK;
}

static void call_on_timer_task_cb(void *arg)
{
    (void)arg;
    s_call_fn();
    xSemaphoreGive(s_call_done);
}

/* The driver polls the PHY on the esp_timer task; MDIO access from there
 * never interleaves with the poll's page select and reads. */
static bool call_on_timer_task(void (*fn)(void))
{
    s_call_fn = fn;
    s_call_ok = false;
    if (esp_timer_start_once(s_call_timer, 0) != ESP_OK) return false;
    return xSemaphoreTake(s_call_done, pdMS_TO_TICKS(2000)) == pdTRUE && s_call_ok;
}

static bool phy_read(uint32_t reg, uint32_t *value)
{
    esp_eth_phy_reg_rw_data_t request = {.reg_addr = reg, .reg_value_p = value};
    return esp_eth_ioctl(s_eth, ETH_CMD_READ_PHY_REG, &request) == ESP_OK;
}

static bool phy_write(uint32_t reg, uint32_t value)
{
    esp_eth_phy_reg_rw_data_t request = {.reg_addr = reg, .reg_value_p = &value};
    return esp_eth_ioctl(s_eth, ETH_CMD_WRITE_PHY_REG, &request) == ESP_OK;
}

static esp_err_t hold_link(esp_eth_phy_t *phy)
{
    (void)phy;
    return ESP_OK;
}

static portMUX_TYPE s_share_lock = portMUX_INITIALIZER_UNLOCKED;
static eth_esp32_emac_rx_counters_t s_rx_at_start, s_rx_from_tests;

static void count_test_receive_errors(void)
{
    eth_esp32_emac_rx_counters_t now;
    esp_eth_mac_esp32_get_rx_counters(&now);
    portENTER_CRITICAL(&s_share_lock);
    s_rx_from_tests.error_frames += now.error_frames - s_rx_at_start.error_frames;
    s_rx_from_tests.crc_errors += now.crc_errors - s_rx_at_start.crc_errors;
    s_rx_from_tests.receive_errors += now.receive_errors - s_rx_at_start.receive_errors;
    s_rx_from_tests.overflow_errors += now.overflow_errors - s_rx_at_start.overflow_errors;
    s_rx_from_tests.descriptor_errors += now.descriptor_errors - s_rx_at_start.descriptor_errors;
    s_rx_from_tests.watchdog_timeouts += now.watchdog_timeouts - s_rx_at_start.watchdog_timeouts;
    s_rx_from_tests.late_collisions += now.late_collisions - s_rx_at_start.late_collisions;
    s_rx_from_tests.dribble_errors += now.dribble_errors - s_rx_at_start.dribble_errors;
    portEXIT_CRITICAL(&s_share_lock);
}

void jetkvm_ethernet_selftest_receive_share(jetkvm_ethernet_receive_t *share)
{
    portENTER_CRITICAL(&s_share_lock);
    share->error_frames = s_rx_from_tests.error_frames;
    share->crc_errors = s_rx_from_tests.crc_errors;
    share->receive_errors = s_rx_from_tests.receive_errors;
    share->overflow_errors = s_rx_from_tests.overflow_errors;
    share->descriptor_errors = s_rx_from_tests.descriptor_errors;
    share->watchdog_timeouts = s_rx_from_tests.watchdog_timeouts;
    share->late_collisions = s_rx_from_tests.late_collisions;
    share->dribble_errors = s_rx_from_tests.dribble_errors;
    portEXIT_CRITICAL(&s_share_lock);
}

/* Returns false only when a PHY write failed; the watchdog calls it
 * directly, so it must not touch s_call_ok. */
static bool restore_link(void)
{
    if (!atomic_exchange(&s_restore_needed, false)) return true;
    (void)esp_timer_stop(s_watchdog);
    atomic_store_explicit(&s_capturing, false, memory_order_release);
    count_test_receive_errors();
    uint32_t crc_off = EMAC_HAL_TDES0_CRC_APPEND_DISABLE;
    (void)esp_eth_ioctl(s_eth, ETH_MAC_ESP_CMD_CLEAR_TDES0_CFG_BITS, &crc_off);
    jetkvm_ethernet_probe_capture(false);
    (void)esp_eth_mac_ptp_disable(s_mac);
    bool anar_ok = false, bmcr_ok = false;
    for (int i = 0; i < 3 && !(anar_ok && bmcr_ok); i++) {
        if (!anar_ok) anar_ok = phy_write(4, s_saved_anar);
        if (!bmcr_ok) {
            bmcr_ok = phy_write(0, (s_saved_bmcr & ~(BMCR_LOOPBACK | BMCR_POWER_DOWN)) | BMCR_AUTONEG |
                                       BMCR_RESTART_AUTONEG);
        }
    }
    const bool ok = anar_ok && bmcr_ok;
    s_phy->get_link = s_saved_get_link;
    /* The poll reports a link change only against the state it last
     * reported, which hold_link froze at up. Down makes the next poll
     * renegotiate speed, duplex and pause into the MAC. */
    s_phy->set_link(s_phy, ETH_LINK_DOWN);
    ESP_LOGI(TAG, "normal link restored%s", ok ? "" : " with PHY write errors");
    return ok;
}

static void restore(void)
{
    s_call_ok = restore_link();
}

static void watchdog_fired(void *arg)
{
    (void)arg;
    atomic_store(&s_aborted, true);
    (void)restore_link();
}

static void setup(void)
{
    if (!phy_read(0, &s_saved_bmcr) || !phy_read(4, &s_saved_anar)) return;
    eth_mac_ptp_config_t ptp = ETH_MAC_ESP_PTP_DEFAULT_CONFIG();
    /* Digital rollover with 40 ns steps of the 40 MHz crystal counts exact
     * nanoseconds; the default binary rollover runs about 1200 ppm fast. */
    ptp.roll_type = ETH_PTP_DIGITAL_ROLLOVER;
    s_saved_get_link = s_phy->get_link;
    s_phy->get_link = hold_link;
    esp_eth_mac_esp32_get_rx_counters(&s_rx_at_start);
    atomic_store(&s_restore_needed, true);
    (void)esp_timer_start_once(s_watchdog, WATCHDOG_US);
    (void)s_mac->set_peer_pause_ability(s_mac, 0);
    s_call_ok = esp_eth_mac_ptp_enable(s_mac, &ptp) == ESP_OK &&
                esp_eth_mac_enable_ts4all(s_mac, true) == ESP_OK &&
                (s_skew_ppm == 0 || esp_eth_mac_adj_ptp_time(s_mac, s_skew_ppm * 1000) == ESP_OK);
}

/* Each change to the PHY or MAC runs on the esp_timer task, as the watchdog
 * does; after the watchdog's restore none of them may touch the link. */
static void power_down(void)
{
    s_call_ok = atomic_load(&s_restore_needed) && phy_write(0, BMCR_POWER_DOWN);
}

static void enter_loopback(void)
{
    s_call_ok = false;
    if (!atomic_load(&s_restore_needed)) return;
    const bool fast = jetkvm_selftest_speeds[s_speed_index] == 100;
    s_call_ok = phy_write(0, BMCR_LOOPBACK | (fast ? BMCR_SPEED_100 : 0) | BMCR_FULL_DUPLEX) &&
                s_mac->set_speed(s_mac, fast ? ETH_SPEED_100M : ETH_SPEED_10M) == ESP_OK &&
                s_mac->set_duplex(s_mac, ETH_DUPLEX_FULL) == ESP_OK;
}

static uint32_t s_bmsr;

static void read_status(void)
{
    s_call_ok = phy_read(1, &s_bmsr);
}

static uint32_t send_burst(size_t size, uint32_t base, double byte_ns)
{
    for (size_t j = 0; j < JETKVM_SELFTEST_BURST; j++) {
        jetkvm_selftest_frame(s_frames + j * CLOCK_LARGE, size, s_mac_address, s_run, base + (uint32_t)j);
    }
    atomic_store(&s_burst_base, base);
    atomic_store(&s_burst_seen, 0);
    atomic_store(&s_burst_intact, 0);
    atomic_store(&s_burst_wrong, 0);
    atomic_store(&s_burst_mask, 0);
    atomic_store(&s_burst_target, JETKVM_SELFTEST_BURST);
    (void)ulTaskNotifyTake(pdTRUE, 0);
    uint32_t sent = 0;
    for (size_t j = 0; j < JETKVM_SELFTEST_BURST && !atomic_load(&s_aborted); j++) {
        const int64_t deadline = esp_timer_get_time() + 50 * 1000;
        esp_err_t err;
        while ((err = esp_eth_transmit(s_eth, s_frames + j * CLOCK_LARGE, size)) == ESP_ERR_NO_MEM &&
               esp_timer_get_time() < deadline) {
            esp_rom_delay_us(5);
        }
        if (err == ESP_OK) sent++;
    }
    const double burst_ms = (double)JETKVM_SELFTEST_BURST * (double)(size + JETKVM_SELFTEST_WIRE_OVERHEAD) * byte_ns / 1e6;
    (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS((uint32_t)burst_ms + 30));
    return sent;
}

static void run_size(size_t size, double byte_ns, uint32_t *seq, jetkvm_selftest_count_t *count)
{
    eth_esp32_emac_rx_counters_t before, after;
    esp_eth_mac_esp32_get_rx_counters(&before);
    jetkvm_selftest_count_t c = {0};
    for (int burst = 0; burst < BURSTS_PER_SIZE && !atomic_load(&s_aborted); burst++) {
        c.sent += send_burst(size, *seq, byte_ns);
        *seq += JETKVM_SELFTEST_BURST;
        c.intact += atomic_load(&s_burst_intact);
        c.wrong_content += atomic_load(&s_burst_wrong);
    }
    esp_eth_mac_esp32_get_rx_counters(&after);
    if (count == NULL) return;
    const uint32_t errors = after.error_frames - before.error_frames;
    c.crc_errors = after.crc_errors - before.crc_errors;
    c.other_errors = errors > c.crc_errors ? errors - c.crc_errors : 0;
    const uint32_t accounted = c.intact + c.wrong_content + errors;
    c.missing = c.sent > accounted ? c.sent - accounted : 0;
    xSemaphoreTake(s_result_lock, portMAX_DELAY);
    *count = c;
    xSemaphoreGive(s_result_lock);
}

static double burst_period(size_t size, double byte_ns, uint32_t *seq)
{
    send_burst(size, *seq, byte_ns);
    *seq += JETKVM_SELFTEST_BURST;
    return jetkvm_selftest_burst_period(s_burst_ts, atomic_load(&s_burst_mask), JETKVM_SELFTEST_BURST,
                                        (double)(size + JETKVM_SELFTEST_WIRE_OVERHEAD) * byte_ns);
}

static void run_clock(double byte_ns, uint32_t *seq, jetkvm_selftest_clock_t *clock)
{
    double ppm[CLOCK_SAMPLES], overhead[CLOCK_SAMPLES];
    size_t n = 0;
    for (int i = 0; i < CLOCK_SAMPLES && !atomic_load(&s_aborted); i++) {
        const double large = burst_period(CLOCK_LARGE, byte_ns, seq);
        const double small = burst_period(CLOCK_SMALL, byte_ns, seq);
        if (jetkvm_selftest_clock_sample(large, small, CLOCK_LARGE, CLOCK_SMALL, byte_ns, &ppm[n], &overhead[n])) n++;
    }
    jetkvm_selftest_clock_t summary;
    jetkvm_selftest_summarize(ppm, overhead, n, &summary);
    xSemaphoreTake(s_result_lock, portMAX_DELAY);
    *clock = summary;
    xSemaphoreGive(s_result_lock);
}

typedef struct {
    size_t at_byte;
    int8_t shift;
    size_t flip_bit;
    uint8_t drop;
    jetkvm_probe_kind_t kind;
} probe_case_t;

static const probe_case_t s_probe_cases[] = {
    {300, 2, 0, 0, JETKVM_PROBE_SHIFTED},
    {500, -2, 0, 0, JETKVM_PROBE_SHIFTED},
    {650, 1, 0, 0, JETKVM_PROBE_SHIFTED},
    {700, -8, 0, 1, JETKVM_PROBE_SHIFTED},
    {0, 0, 400 * 8 + 3, 0, JETKVM_PROBE_BIT_ERRORS},
    {0, 0, 0, 0, JETKVM_PROBE_PAYLOAD_INTACT},
};

#define PROBE_CHECK_SIZE 1000

static bool probe_case_passed(const probe_case_t *expected, const jetkvm_probe_stats_t *stats, uint32_t before)
{
    if (stats->recent_count != before + 1) return false;
    const jetkvm_probe_record_t *r = &stats->recent[before % JETKVM_PROBE_RECENT];
    const uint32_t length = PROBE_CHECK_SIZE - expected->drop + 4;
    if (r->kind != expected->kind || r->length != length || r->expected_length != PROBE_CHECK_SIZE + 4) return false;
    if (expected->kind == JETKVM_PROBE_SHIFTED) {
        return r->shift_bits == expected->shift && r->first_wrong >= expected->at_byte &&
               r->first_wrong <= expected->at_byte + 1;
    }
    if (expected->kind == JETKVM_PROBE_BIT_ERRORS) return r->first_wrong == expected->flip_bit / 8;
    return true;
}

static void set_half_duplex(void)
{
    s_call_ok = atomic_load(&s_restore_needed) && s_mac->set_duplex(s_mac, ETH_DUPLEX_HALF) == ESP_OK;
}

static void set_full_duplex(void)
{
    s_call_ok = atomic_load(&s_restore_needed) && s_mac->set_duplex(s_mac, ETH_DUPLEX_FULL) == ESP_OK;
}

static void run_probe_check(void)
{
    uint32_t crc_off = EMAC_HAL_TDES0_CRC_APPEND_DISABLE;
    uint32_t passes = 0;
    int32_t first_failure = -1;
    const size_t count = sizeof(s_probe_cases) / sizeof(s_probe_cases[0]);
    if (atomic_load(&s_aborted)) return;
    jetkvm_ethernet_probe_capture(true);
    if (esp_eth_ioctl(s_eth, ETH_MAC_ESP_CMD_SET_TDES0_CFG_BITS, &crc_off) == ESP_OK) {
        for (size_t i = 0; i < count && !atomic_load(&s_aborted); i++) {
            const probe_case_t *c = &s_probe_cases[i];
            jetkvm_probe_stats_t stats;
            jetkvm_ethernet_probe_snapshot(&stats, true);
            const uint32_t before = stats.recent_count;
            const size_t length = jetkvm_probe_build(s_frames, PROBE_CHECK_SIZE, s_mac_address, c->at_byte, c->shift,
                                                     c->flip_bit, c->drop);
            (void)esp_eth_transmit(s_eth, s_frames, length);
            vTaskDelay(pdMS_TO_TICKS(20));
            jetkvm_ethernet_probe_snapshot(&stats, true);
            if (probe_case_passed(c, &stats, before)) {
                passes++;
            } else if (first_failure < 0) {
                first_failure = (int32_t)i;
            }
        }
    }
    (void)esp_eth_ioctl(s_eth, ETH_MAC_ESP_CMD_CLEAR_TDES0_CFG_BITS, &crc_off);
    jetkvm_ethernet_probe_capture(false);
    xSemaphoreTake(s_result_lock, portMAX_DELAY);
    s_result.probe_checks = (uint32_t)count;
    s_result.probe_passes = passes;
    s_result.probe_first_failure = first_failure;
    xSemaphoreGive(s_result_lock);
}

#define COLLISION_FRAMES 4

static jetkvm_ethernet_transmit_t s_tx_from_tests;

static void run_collision_check(double byte_ns, uint32_t *seq)
{
    jetkvm_ethernet_transmit_t before, after;
    jetkvm_ethernet_transmit_snapshot(&before);
    if (!call_on_timer_task(set_half_duplex)) return;
    for (size_t j = 0; j < COLLISION_FRAMES; j++) {
        jetkvm_selftest_frame(s_frames + j * CLOCK_LARGE, CLOCK_LARGE, s_mac_address, s_run, *seq + (uint32_t)j);
        (void)esp_eth_transmit(s_eth, s_frames + j * CLOCK_LARGE, CLOCK_LARGE);
    }
    *seq += COLLISION_FRAMES;
    /* 16 attempts with up to 1023 slot times of backoff each take up to
     * about 40 ms per frame at 100 Mbit/s. */
    vTaskDelay(pdMS_TO_TICKS(400));
    (void)call_on_timer_task(set_full_duplex);
    /* Each descriptor's status is read when the driver reuses it. */
    send_burst(64, *seq, byte_ns);
    *seq += JETKVM_SELFTEST_BURST;
    jetkvm_ethernet_transmit_snapshot(&after);
    const jetkvm_ethernet_transmit_t delta = {
        .error_frames = after.error_frames - before.error_frames,
        .underflows = after.underflows - before.underflows,
        .late_collisions = after.late_collisions - before.late_collisions,
        .excessive_collisions = after.excessive_collisions - before.excessive_collisions,
        .collisions = after.collisions - before.collisions,
        .no_carrier = after.no_carrier - before.no_carrier,
        .loss_of_carrier = after.loss_of_carrier - before.loss_of_carrier,
        .deferred = after.deferred - before.deferred,
        .excessive_deferral = after.excessive_deferral - before.excessive_deferral,
        .jabber_timeouts = after.jabber_timeouts - before.jabber_timeouts,
        .flushed = after.flushed - before.flushed,
    };
    xSemaphoreTake(s_result_lock, portMAX_DELAY);
    s_tx_from_tests.error_frames += delta.error_frames;
    s_tx_from_tests.underflows += delta.underflows;
    s_tx_from_tests.late_collisions += delta.late_collisions;
    s_tx_from_tests.excessive_collisions += delta.excessive_collisions;
    s_tx_from_tests.collisions += delta.collisions;
    s_tx_from_tests.no_carrier += delta.no_carrier;
    s_tx_from_tests.loss_of_carrier += delta.loss_of_carrier;
    s_tx_from_tests.deferred += delta.deferred;
    s_tx_from_tests.excessive_deferral += delta.excessive_deferral;
    s_tx_from_tests.jabber_timeouts += delta.jabber_timeouts;
    s_tx_from_tests.flushed += delta.flushed;
    s_result.collision_checked = true;
    s_result.collision_frames = COLLISION_FRAMES;
    s_result.collision_errors = delta.error_frames;
    s_result.collision_count = delta.collisions;
    s_result.collision_late = delta.late_collisions;
    s_result.collision_excessive = delta.excessive_collisions;
    xSemaphoreGive(s_result_lock);
}

void jetkvm_ethernet_selftest_transmit_share(jetkvm_ethernet_transmit_t *share)
{
    *share = (jetkvm_ethernet_transmit_t){0};
    if (s_result_lock == NULL) return;
    xSemaphoreTake(s_result_lock, portMAX_DELAY);
    *share = s_tx_from_tests;
    xSemaphoreGive(s_result_lock);
}

static void finish(const char *error)
{
    xSemaphoreTake(s_result_lock, portMAX_DELAY);
    s_result.state = error ? JETKVM_SELFTEST_FAILED : JETKVM_SELFTEST_DONE;
    s_result.error = error;
    s_result.other_frames = atomic_load(&s_other_frames);
    s_result.finished_uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    xSemaphoreGive(s_result_lock);
}

static void selftest_task(void *arg)
{
    (void)arg;
    /* The HTTP answer leaves before the link goes away. */
    vTaskDelay(pdMS_TO_TICKS(1000));
    const char *error = NULL;
    uint32_t seq = 0;
    if (!call_on_timer_task(setup)) {
        error = "the PHY or the timestamp unit did not answer";
    } else {
        atomic_store_explicit(&s_capturing, true, memory_order_release);
    }
    for (size_t i = 0; error == NULL && i < JETKVM_SELFTEST_SPEEDS && !atomic_load(&s_aborted); i++) {
        s_speed_index = i;
        const double byte_ns = 8000.0 / jetkvm_selftest_speeds[i];
        /* The first IP101 loopback after a speed change can pass no frames
         * although BMSR shows link; a power-down restarts its loopback path.
         * One probe burst of full frames decides each attempt. */
        uint32_t attempts = 0;
        bool clean = false;
        while (!clean && attempts < 3 && !atomic_load(&s_aborted)) {
            if (attempts++ > 0) {
                if (!call_on_timer_task(power_down)) break;
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            if (!call_on_timer_task(enter_loopback)) break;
            for (int wait = 0; wait < 20; wait++) {
                vTaskDelay(pdMS_TO_TICKS(100));
                if (!call_on_timer_task(read_status) || (s_bmsr & BMSR_LINK)) break;
            }
            ESP_LOGI(TAG, "loopback at %u Mbit/s, attempt %lu: bmsr %04lx", jetkvm_selftest_speeds[i],
                     (unsigned long)attempts, (unsigned long)s_bmsr);
            vTaskDelay(pdMS_TO_TICKS(100));
            clean = send_burst(CLOCK_LARGE, seq, byte_ns) == JETKVM_SELFTEST_BURST &&
                    atomic_load(&s_burst_intact) == JETKVM_SELFTEST_BURST;
            seq += JETKVM_SELFTEST_BURST;
        }
        xSemaphoreTake(s_result_lock, portMAX_DELAY);
        s_result.attempts[i] = attempts;
        xSemaphoreGive(s_result_lock);
        if (!s_call_ok) {
            error = "the PHY refused loopback";
            break;
        }
        run_size(64, byte_ns, &seq, NULL);
        for (size_t s = 0; s < JETKVM_SELFTEST_SIZES && !atomic_load(&s_aborted); s++) {
            run_size(jetkvm_selftest_sizes[s], byte_ns, &seq, &s_result.counts[i][s]);
        }
        run_clock(byte_ns, &seq, &s_result.clock[i]);
        if (i == 0) {
            run_probe_check();
            run_collision_check(byte_ns, &seq);
        }
    }
    if (!call_on_timer_task(restore) && error == NULL) error = "the PHY did not take the normal link settings back";
    if (atomic_load(&s_aborted)) error = "the test stopped after 60 s and the normal link was restored";
    finish(error);
    ESP_LOGI(TAG, "finished: %s", error ? error : "done");
    heap_caps_free(s_frames);
    s_frames = NULL;
    s_task = NULL;
    atomic_store(&s_running, false);
    vTaskDeleteWithCaps(NULL);
}

void jetkvm_ethernet_selftest_attach(void *eth_handle, void *esp_netif)
{
    s_eth = eth_handle;
    s_result_lock = xSemaphoreCreateMutex();
    s_call_done = xSemaphoreCreateBinary();
    const esp_timer_create_args_t call_args = {.callback = call_on_timer_task_cb, .name = "eth_test_call"};
    const esp_timer_create_args_t watchdog_args = {.callback = watchdog_fired, .name = "eth_test_wd"};
    if (s_result_lock == NULL || s_call_done == NULL ||
        esp_eth_get_mac_instance(eth_handle, &s_mac) != ESP_OK ||
        esp_eth_get_phy_instance(eth_handle, &s_phy) != ESP_OK ||
        esp_eth_ioctl(eth_handle, ETH_CMD_G_MAC_ADDR, s_mac_address) != ESP_OK ||
        esp_timer_create(&call_args, &s_call_timer) != ESP_OK ||
        esp_timer_create(&watchdog_args, &s_watchdog) != ESP_OK ||
        esp_eth_update_input_path_info(eth_handle, selftest_input, esp_netif) != ESP_OK) {
        ESP_LOGE(TAG, "self-test unavailable");
        s_eth = NULL;
        return;
    }
    jetkvm_ethernet_probe_attach(s_mac_address);
}

esp_err_t jetkvm_ethernet_selftest_start(int32_t ptp_skew_ppm)
{
    if (s_eth == NULL) return ESP_ERR_NOT_SUPPORTED;
    jetkvm_ethernet_receive_t link;
    jetkvm_ethernet_receive_snapshot(&link);
    bool expected = false;
    if (!link.link_up || !atomic_compare_exchange_strong(&s_running, &expected, true)) return ESP_ERR_INVALID_STATE;
    s_frames = heap_caps_malloc(JETKVM_SELFTEST_BURST * CLOCK_LARGE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_frames == NULL) {
        atomic_store(&s_running, false);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_result_lock, portMAX_DELAY);
    const uint32_t runs = s_result.runs + 1;
    s_result = (jetkvm_selftest_result_t){
        .state = JETKVM_SELFTEST_RUNNING, .runs = runs, .ptp_skew_ppm = ptp_skew_ppm};
    xSemaphoreGive(s_result_lock);
    s_run = (uint16_t)(esp_timer_get_time() ^ runs);
    s_skew_ppm = ptp_skew_ppm;
    atomic_store(&s_aborted, false);
    atomic_store(&s_other_frames, 0);
    if (xTaskCreatePinnedToCoreWithCaps(selftest_task, "eth_selftest", 4096, NULL, 17, &s_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        heap_caps_free(s_frames);
        s_frames = NULL;
        finish("no memory for the test task");
        atomic_store(&s_running, false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool jetkvm_ethernet_selftest_running(void)
{
    return atomic_load(&s_running);
}

void jetkvm_ethernet_selftest_snapshot(jetkvm_selftest_result_t *result)
{
    *result = (jetkvm_selftest_result_t){0};
    if (s_result_lock == NULL) return;
    xSemaphoreTake(s_result_lock, portMAX_DELAY);
    *result = s_result;
    xSemaphoreGive(s_result_lock);
}
#else
void jetkvm_ethernet_selftest_attach(void *eth_handle, void *esp_netif)
{
    (void)eth_handle;
    (void)esp_netif;
}

esp_err_t jetkvm_ethernet_selftest_start(int32_t ptp_skew_ppm)
{
    (void)ptp_skew_ppm;
    return ESP_ERR_NOT_SUPPORTED;
}

bool jetkvm_ethernet_selftest_running(void)
{
    return false;
}

void jetkvm_ethernet_selftest_transmit_share(jetkvm_ethernet_transmit_t *share)
{
    *share = (jetkvm_ethernet_transmit_t){0};
}

void jetkvm_ethernet_selftest_receive_share(jetkvm_ethernet_receive_t *share)
{
    (void)share;
}

void jetkvm_ethernet_selftest_snapshot(jetkvm_selftest_result_t *result)
{
    *result = (jetkvm_selftest_result_t){0};
}
#endif
