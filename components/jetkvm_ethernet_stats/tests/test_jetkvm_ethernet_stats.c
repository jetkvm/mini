#include "jetkvm_ethernet_selftest.h"
#include "jetkvm_ethernet_stats.h"
#include "lwip/esp_netif_net_stack.h"
#include "lwip/netif.h"

#include <assert.h>
#include <math.h>
#include <string.h>

static esp_err_t s_result = ESP_OK;

esp_err_t ethernetif_input(void *netif, void *buffer, size_t len, void *l2_buffer)
{
    (void)netif;
    (void)buffer;
    (void)len;
    (void)l2_buffer;
    return s_result;
}

static void test_lengths_count_every_frame_passed_up(void)
{
    struct netif netif = {.up = true};
    unsigned char frame[1514] = {0};
    const size_t lengths[] = {60, 128, 129, 256, 600, 1024, 1025, 1514};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        assert(jetkvm_ethernet_input(&netif, frame, lengths[i], NULL) == ESP_OK);
    }
    s_result = ESP_ERR_NO_MEM;
    assert(jetkvm_ethernet_input(&netif, frame, 1400, NULL) == ESP_ERR_NO_MEM);
    s_result = ESP_OK;

    jetkvm_ethernet_receive_t receive;
    jetkvm_ethernet_receive_snapshot(&receive);
    const uint32_t expected[JETKVM_ETHERNET_LENGTH_BUCKETS] = {2, 2, 0, 1, 1, 3};
    assert(memcmp(receive.lengths, expected, sizeof(expected)) == 0);

    jetkvm_ethernet_rx_stats_t stack;
    jetkvm_ethernet_rx_stats_snapshot(&stack);
    assert(stack.netif_input_calls == 9);
    assert(stack.pbuf_allocation_failures == 1);
}

static void test_link_down_keeps_the_last_negotiated_mode(void)
{
    jetkvm_ethernet_receive_t receive;
    jetkvm_ethernet_receive_snapshot(&receive);
    assert(!receive.installed && !receive.link_up && receive.link_ups == 0);

    static int eth_handle;
    jetkvm_ethernet_set_installed(&eth_handle, NULL);
    jetkvm_ethernet_set_link(true, 100, true);
    jetkvm_ethernet_set_link(false, 0, false);
    jetkvm_ethernet_set_link(true, 10, false);
    jetkvm_ethernet_set_link(false, 0, false);
    jetkvm_ethernet_receive_snapshot(&receive);
    assert(receive.installed && !receive.link_up);
    assert(receive.link_speed_mbps == 10 && !receive.link_full_duplex);
    assert(receive.link_ups == 2);
}

static void test_speed_query_accepts_only_10_and_auto(void)
{
    assert(jetkvm_ethernet_parse_speed("10") == 10);
    assert(jetkvm_ethernet_parse_speed("auto") == 0);
    assert(jetkvm_ethernet_parse_speed(NULL) == -1);
    assert(jetkvm_ethernet_parse_speed("") == -1);
    assert(jetkvm_ethernet_parse_speed("100") == -1);
    assert(jetkvm_ethernet_parse_speed("10x") == -1);
    assert(jetkvm_ethernet_parse_speed("AUTO") == -1);
}

static void test_advertisement_changes_only_the_100base_tx_bits(void)
{
    assert(jetkvm_ethernet_advertisement(0x0DE1, true) == 0x0C61);
    assert(jetkvm_ethernet_advertisement(0x0C61, false) == 0x0DE1);
    assert(jetkvm_ethernet_advertisement(0x0C61, true) == 0x0C61);
}

static void test_loopback_frames_tell_intact_from_damaged_and_foreign(void)
{
    static const uint8_t mac[6] = {0x80, 0xF1, 0xB2, 0xDC, 0x46, 0xF2};
    uint8_t frame[1514];
    uint32_t seq = 0;
    for (size_t i = 0; i < JETKVM_SELFTEST_SIZES; i++) {
        const size_t len = jetkvm_selftest_sizes[i];
        jetkvm_selftest_frame(frame, len, mac, 0x1234, 70000 + (uint32_t)i);
        assert(memcmp(frame, mac, 6) == 0 && memcmp(frame + 6, mac, 6) == 0);
        assert(jetkvm_selftest_classify(frame, len, 0x1234, &seq) == JETKVM_SELFTEST_INTACT);
        assert(seq == 70000 + i);
        assert(jetkvm_selftest_classify(frame, len, 0x1235, &seq) == JETKVM_SELFTEST_FOREIGN);
        assert(jetkvm_selftest_classify(frame, len - 1, 0x1234, &seq) == JETKVM_SELFTEST_WRONG);
        frame[len - 1] ^= 0x10;
        assert(jetkvm_selftest_classify(frame, len, 0x1234, &seq) == JETKVM_SELFTEST_WRONG);
    }
    jetkvm_selftest_frame(frame, 512, mac, 1, 5);
    uint8_t other[512];
    jetkvm_selftest_frame(other, 512, mac, 1, 6);
    assert(memcmp(frame + JETKVM_SELFTEST_HEADER, other + JETKVM_SELFTEST_HEADER, 512 - JETKVM_SELFTEST_HEADER) != 0);
    frame[13] = 0x00;
    assert(jetkvm_selftest_classify(frame, 512, 1, &seq) == JETKVM_SELFTEST_FOREIGN);
}

static void spaced(int64_t *ts, size_t count, double period)
{
    for (size_t i = 0; i < count; i++) ts[i] = 1000000000LL + (int64_t)llround((double)i * period);
}

static void test_burst_period_uses_only_back_to_back_neighbours(void)
{
    const double nominal = 1538 * 80.0;
    const double period = nominal * 1.0008;
    int64_t ts[JETKVM_SELFTEST_BURST];
    spaced(ts, JETKVM_SELFTEST_BURST, period);
    assert(fabs(jetkvm_selftest_burst_period(ts, 0xFFFF, JETKVM_SELFTEST_BURST, nominal) - period) < 0.1);
    for (size_t i = 9; i < JETKVM_SELFTEST_BURST; i++) ts[i] += 5000;
    assert(fabs(jetkvm_selftest_burst_period(ts, 0xFFFF, JETKVM_SELFTEST_BURST, nominal) - period) < 0.1);
    assert(fabs(jetkvm_selftest_burst_period(ts, 0xFFFF & ~(1U << 4), JETKVM_SELFTEST_BURST, nominal) - period) < 0.1);
    assert(jetkvm_selftest_burst_period(ts, 0x5555, JETKVM_SELFTEST_BURST, nominal) == 0);
    assert(jetkvm_selftest_burst_period(ts, 0x00FF, JETKVM_SELFTEST_BURST, nominal) == 0);
    spaced(ts, JETKVM_SELFTEST_BURST, nominal * 1.003);
    assert(jetkvm_selftest_burst_period(ts, 0xFFFF, JETKVM_SELFTEST_BURST, nominal) == 0);
}

static void test_clock_sample_finds_the_offset_without_assuming_the_gap(void)
{
    const double ppm_true = 800.0;
    for (int speed = 0; speed < 2; speed++) {
        const double nominal = speed ? 800.0 : 80.0;
        const double byte_ns = nominal / (1 + ppm_true / 1e6);
        double ppm = 0, overhead = 0;
        assert(jetkvm_selftest_clock_sample((1514 + 24) * byte_ns, (514 + 24) * byte_ns, 1514, 514,
                                            nominal, &ppm, &overhead));
        assert(fabs(ppm - ppm_true) < 1e-6);
        assert(fabs(overhead - 24) < 1e-9);
        assert(jetkvm_selftest_clock_sample((1514 + 25) * nominal, (514 + 24) * nominal, 1514, 514,
                                            nominal, &ppm, &overhead));
        assert(fabs(ppm - (1000.0 / 1001.0 - 1) * 1e6) < 1e-6);
    }
    double ppm, overhead;
    assert(!jetkvm_selftest_clock_sample(0, 43040, 1514, 514, 80, &ppm, &overhead));
    assert(!jetkvm_selftest_clock_sample(43040, 123040, 1514, 514, 80, &ppm, &overhead));
}

static void test_clock_summary_is_mean_and_sample_spread(void)
{
    const double ppm[] = {10, 20, 30}, overhead[] = {23.9, 24.0, 24.1};
    jetkvm_selftest_clock_t clock;
    jetkvm_selftest_summarize(ppm, overhead, 3, &clock);
    assert(clock.samples == 3 && fabs(clock.ppm - 20) < 1e-9 && fabs(clock.spread_ppm - 10) < 1e-9);
    assert(fabs(clock.overhead_bytes - 24) < 1e-9);
    jetkvm_selftest_summarize(ppm, overhead, 0, &clock);
    assert(clock.samples == 0 && clock.ppm == 0 && clock.spread_ppm == 0);
}

int main(void)
{
    test_loopback_frames_tell_intact_from_damaged_and_foreign();
    test_burst_period_uses_only_back_to_back_neighbours();
    test_clock_sample_finds_the_offset_without_assuming_the_gap();
    test_clock_summary_is_mean_and_sample_spread();
    test_speed_query_accepts_only_10_and_auto();
    test_advertisement_changes_only_the_100base_tx_bits();
    test_lengths_count_every_frame_passed_up();
    test_link_down_keeps_the_last_negotiated_mode();
    return 0;
}
