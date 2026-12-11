#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t netif_input_calls;
    uint32_t netif_input_accepted;
    uint32_t pbuf_allocation_failures;
    uint32_t tcpip_enqueue_failures;
    uint32_t netif_down_drops;
    uint32_t invalid_input_drops;
    uint32_t other_input_errors;
    uint32_t emac_rx_task_priority;
} jetkvm_ethernet_rx_stats_t;

/**
 * Ethernet netstack input wrapper used in place of ethernetif_input().
 *
 * The return values of ESP-IDF's ethernetif_input() identify the two software
 * RX loss boundaries which are invisible to the EMAC missed-frame counters:
 * ESP_ERR_NO_MEM is the custom-pbuf allocation, while ESP_FAIL on a valid, up
 * interface is the non-blocking tcpip_inpkt() enqueue path.
 */
esp_err_t jetkvm_ethernet_input(void *netif, void *buffer, size_t len,
                                void *l2_buffer);

void jetkvm_ethernet_rx_stats_set_task_priority(uint32_t priority);
void jetkvm_ethernet_rx_stats_snapshot(jetkvm_ethernet_rx_stats_t *stats);

/* Frame lengths without the CRC, as the EMAC driver passes them up: up to
 * 128, 256, 512, 768 and 1024 bytes, and longer. */
#define JETKVM_ETHERNET_LENGTH_BUCKETS 6
/* The MMC's own length ranges, with the CRC: 64, 65-127, 128-255, 256-511,
 * 512-1023 and 1024 bytes or more, good and bad frames. */
#define JETKVM_ETHERNET_MMC_LENGTH_BUCKETS 6

typedef struct {
    bool installed;
    bool link_up;
    uint32_t link_speed_mbps;
    bool link_full_duplex;
    uint32_t link_ups;
    bool link_limit10;
    uint32_t lengths[JETKVM_ETHERNET_LENGTH_BUCKETS];
    uint32_t missed_no_descriptor;
    uint32_t fifo_overflows;
    uint32_t hw_feature;
    bool mmc;
    uint32_t mmc_frames;
    uint32_t mmc_crc_errors;
    uint32_t mmc_alignment_errors;
    uint32_t mmc_runt_frames;
    uint32_t mmc_jabber_frames;
    uint32_t mmc_undersize_frames;
    uint32_t mmc_oversize_frames;
    uint32_t mmc_length_errors;
    uint32_t mmc_fifo_overflows;
    uint32_t mmc_watchdog_errors;
    uint32_t mmc_receive_errors;
    uint32_t mmc_lengths[JETKVM_ETHERNET_MMC_LENGTH_BUCKETS];
    uint32_t error_frames;
    uint32_t crc_errors;
    uint32_t receive_errors;
    uint32_t overflow_errors;
    uint32_t descriptor_errors;
    uint32_t watchdog_timeouts;
    uint32_t late_collisions;
    uint32_t dribble_errors;
    uint32_t last_error_status;
    uint32_t last_error_length;
    uint32_t no_buffer_drops;
    uint32_t truncated_frames;
    uint32_t copy_errors;
} jetkvm_ethernet_receive_t;

/* IP101 registers 0-6, 20 (page select) and 30 (page 16: mode and link). */
#define JETKVM_ETHERNET_PHY_REGISTERS 9

typedef struct {
    uint8_t address;
    bool valid;
    uint16_t value;
} jetkvm_ethernet_phy_register_t;

typedef struct {
    jetkvm_ethernet_phy_register_t registers[JETKVM_ETHERNET_PHY_REGISTERS];
} jetkvm_ethernet_phy_t;

void jetkvm_ethernet_set_installed(void *eth_handle, void *phy);
/* 10 for "10", 0 for "auto", -1 for anything else. */
int jetkvm_ethernet_parse_speed(const char *value);
/* Register 4 with the 100BASE-TX bits cleared (limit10) or set. */
uint16_t jetkvm_ethernet_advertisement(uint16_t anar, bool limit10);
/* Rewrites the advertisement and restarts negotiation 500 ms later; nothing
 * is stored. ESP_ERR_NOT_SUPPORTED without an installed Ethernet driver. */
esp_err_t jetkvm_ethernet_request_limit(bool limit10);
/* Reads the registers on the esp_timer task, where the driver polls the
 * PHY, so that the two never share the MDIO bus. A register that could not
 * be read has valid false. */
void jetkvm_ethernet_read_phy(jetkvm_ethernet_phy_t *phy);
void jetkvm_ethernet_set_link(bool up, uint32_t speed_mbps, bool full_duplex);
void jetkvm_ethernet_receive_snapshot(jetkvm_ethernet_receive_t *receive);

#ifdef __cplusplus
}
#endif
