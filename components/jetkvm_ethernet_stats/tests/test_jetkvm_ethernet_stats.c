#include "jetkvm_ethernet_stats.h"
#include "lwip/esp_netif_net_stack.h"
#include "lwip/netif.h"

#include <assert.h>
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

int main(void)
{
    test_speed_query_accepts_only_10_and_auto();
    test_advertisement_changes_only_the_100base_tx_bits();
    test_lengths_count_every_frame_passed_up();
    test_link_down_keeps_the_last_negotiated_mode();
    return 0;
}
