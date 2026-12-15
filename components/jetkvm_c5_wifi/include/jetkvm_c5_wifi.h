#pragma once

#include "esp_err.h"
#include "jetkvm_control.h"

/* Provision the ESP32-C5, start ESP-Hosted/SDIO and leave Wi-Fi running. */
esp_err_t jetkvm_c5_wifi_start(void);

/* Cached state; changing the band reconnects asynchronously after the RPC reply. */
bool jetkvm_c5_wifi_get_settings(jetkvm_wifi_settings_t *settings, void *ctx);
const char *jetkvm_c5_wifi_set_band(jetkvm_wifi_band_t band, void *ctx);
void jetkvm_c5_wifi_pause_link_details(bool paused);

/* Saved networks. These run on the RPC task and never wait for the radio:
 * a scan or a connect-now request runs later on the connection task. */
bool jetkvm_c5_wifi_scan_networks(bool refresh, jetkvm_wifi_scan_t *scan, void *ctx);
const char *jetkvm_c5_wifi_save_network(const jetkvm_wifi_network_request_t *request,
                                        bool *connecting, void *ctx);
const char *jetkvm_c5_wifi_remove_network(const char *ssid, void *ctx);
const char *jetkvm_c5_wifi_connect_network(const char *ssid, void *ctx);

/* BLE Wi-Fi setup from the local menu. Start leaves the current network and
 * joins no saved network until a phone sets up a new one, stop is called, or
 * no phone connects for 10 minutes; the band is Auto meanwhile. Stop returns
 * to the saved networks. Both return at once (NULL or an error message). */
const char *jetkvm_c5_wifi_start_setup(void);
const char *jetkvm_c5_wifi_stop_setup(void);

/* Access point mode: the device runs its own Wi-Fi network (WPA2, 2.4 GHz,
 * 192.168.4.1) in place of joining one, for use where there is no network to
 * join. A start takes the radio from every other state, also from BLE setup,
 * and Wi-Fi setup from the menu ends the mode. A start from the display
 * (`from_display`) stays on, also over a restart, until it is turned off. A
 * start by RPC takes the caller's own connection away, so it ends after 5
 * minutes unless a device joins the access point; from the first device on
 * it stays on in the same way. Both calls return at once. */
const char *jetkvm_c5_wifi_set_access_point(bool enabled, bool from_display);
const char *jetkvm_c5_wifi_set_access_point_rpc(bool enabled, void *ctx);
bool jetkvm_c5_wifi_get_access_point(jetkvm_wifi_access_point_t *access_point, void *ctx);
