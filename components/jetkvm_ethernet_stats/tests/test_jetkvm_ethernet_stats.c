#include "jetkvm_ethernet_probe.h"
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

static const uint8_t probe_mac[6] = {0x30, 0x52, 0x53, 0x1b, 0xc5, 0xf5};

static void test_probe_finds_each_wire_shift_where_it_starts(void)
{
    static uint8_t frame[1600];
    const int shifts[] = {1, 2, 4, 8, -1, -2, -4, -8};
    for (size_t i = 0; i < sizeof(shifts) / sizeof(shifts[0]); i++) {
        const size_t length = jetkvm_probe_build(frame, 1000, probe_mac, 300, shifts[i], 0, 0);
        assert(length == 1004);
        const jetkvm_probe_result_t r = jetkvm_probe_analyze(frame, length, probe_mac);
        assert(r.kind == JETKVM_PROBE_SHIFTED);
        assert(r.shift_bits == shifts[i]);
        assert(r.first_wrong >= 300 && r.first_wrong <= 301);
        assert(r.expected_length == 1004);
    }
    const size_t length = jetkvm_probe_build(frame, 1000, probe_mac, 20, 2, 0, 0);
    const jetkvm_probe_result_t early = jetkvm_probe_analyze(frame, length, probe_mac);
    assert(early.kind == JETKVM_PROBE_SHIFTED && early.shift_bits == 2);
    assert(early.first_wrong == JETKVM_PROBE_PAYLOAD_OFFSET && early.expected_length == 0);
}

static void test_probe_tells_bit_errors_and_intact_payloads_from_shifts(void)
{
    static uint8_t frame[1600];
    size_t length = jetkvm_probe_build(frame, 1000, probe_mac, 0, 0, 400 * 8 + 3, 0);
    jetkvm_probe_result_t r = jetkvm_probe_analyze(frame, length, probe_mac);
    assert(r.kind == JETKVM_PROBE_BIT_ERRORS && r.first_wrong == 400 && r.wrong_bits == 1);
    frame[700] ^= 0x41;
    r = jetkvm_probe_analyze(frame, length, probe_mac);
    assert(r.kind == JETKVM_PROBE_BIT_ERRORS && r.first_wrong == 400 && r.wrong_bits == 3);
    length = jetkvm_probe_build(frame, 1000, probe_mac, 0, 0, 0, 0);
    r = jetkvm_probe_analyze(frame, length, probe_mac);
    assert(r.kind == JETKVM_PROBE_PAYLOAD_INTACT && r.expected_length == 1004);
    length = jetkvm_probe_build(frame, 1000, probe_mac, 990, 2, 0, 0);
    assert(jetkvm_probe_analyze(frame, length, probe_mac).kind == JETKVM_PROBE_TOO_LATE);
    const uint8_t other[6] = {2, 0, 0, 0, 0, 1};
    assert(jetkvm_probe_analyze(frame, length, other).kind == JETKVM_PROBE_NOT_PROBE);
    memset(frame + JETKVM_PROBE_PAYLOAD_OFFSET, 0x55, 900);
    assert(jetkvm_probe_analyze(frame, length, probe_mac).kind == JETKVM_PROBE_NOT_PROBE);
}

static void test_probe_counts_intact_requests_and_records_histograms(void)
{
    static uint8_t frame[1600];
    jetkvm_probe_build(frame, 600, probe_mac, 0, 0, 0, 0);
    assert(jetkvm_probe_is_intact(frame, 600, probe_mac));
    const uint8_t other[6] = {2, 0, 0, 0, 0, 1};
    assert(!jetkvm_probe_is_intact(frame, 600, other));
    frame[34] = 0;
    assert(!jetkvm_probe_is_intact(frame, 600, probe_mac));

    jetkvm_probe_stats_t stats = {0};
    size_t length = jetkvm_probe_build(frame, 1000, probe_mac, 700, -8, 0, 1);
    jetkvm_probe_result_t r = jetkvm_probe_analyze(frame, length, probe_mac);
    jetkvm_probe_record(&stats, &r, length);
    length = jetkvm_probe_build(frame, 300, probe_mac, 200, 2, 0, 0);
    r = jetkvm_probe_analyze(frame, length, probe_mac);
    jetkvm_probe_record(&stats, &r, length);
    r = jetkvm_probe_analyze(frame, length, other);
    jetkvm_probe_record(&stats, &r, length);
    assert(stats.damaged == 2 && stats.unrecognized == 1);
    assert(stats.length_delta[4 - 1] == 1 && stats.length_delta[4] == 1);
    assert(stats.first_wrong[700 / 128] == 1 && stats.first_wrong[200 / 128] == 1);
    assert(stats.shift[8 - 8] == 1 && stats.shift[8 + 2] == 1);
    assert(stats.error_lengths[4] == 1 && stats.error_lengths[2] == 2);
    assert(stats.recent_count == 2 && stats.recent[0].length == 1003 && stats.recent[0].shift_bits == -8);
}

static void test_link_log_keeps_the_last_events_in_time_order(void)
{
    jetkvm_ethernet_link_log_t ring = {0}, out;
    size_t next = 0;
    for (uint32_t i = 1; i <= 3; i++) {
        jetkvm_ethernet_link_log_add(&ring, &next, &(jetkvm_ethernet_link_event_t){.uptime_ms = i});
    }
    jetkvm_ethernet_link_log_order(&ring, next, &out);
    assert(out.total == 3 && out.count == 3);
    assert(out.events[0].uptime_ms == 1 && out.events[2].uptime_ms == 3);
    for (uint32_t i = 4; i <= 20; i++) {
        jetkvm_ethernet_link_event_t *slot =
            jetkvm_ethernet_link_log_add(&ring, &next, &(jetkvm_ethernet_link_event_t){.uptime_ms = i});
        slot->monitor = (uint16_t)(i * 2);
    }
    jetkvm_ethernet_link_log_order(&ring, next, &out);
    assert(out.total == 20 && out.count == JETKVM_ETHERNET_LINK_EVENTS);
    for (size_t i = 0; i < JETKVM_ETHERNET_LINK_EVENTS; i++) {
        assert(out.events[i].uptime_ms == 5 + i);
        assert(out.events[i].monitor == (5 + i) * 2);
    }
}

int main(void)
{
    test_link_log_keeps_the_last_events_in_time_order();
    test_probe_finds_each_wire_shift_where_it_starts();
    test_probe_tells_bit_errors_and_intact_payloads_from_shifts();
    test_probe_counts_intact_requests_and_records_histograms();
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
