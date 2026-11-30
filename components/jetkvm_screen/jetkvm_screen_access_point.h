#pragma once

#include <stdbool.h>

#include "lvgl.h"

/*
 * Access point mode on the Wi-Fi board: the device runs its own Wi-Fi network
 * for use where there is no network to join. The user reads "Hotspot Mode".
 *
 * Menu > Hotspot Mode turns the mode on and off. The entry follows
 * Regulatory, is on the menu in every state of the device and reads "Hotspot
 * Mode: Off" or "Hotspot Mode: On"; accepting it asks the screen's RPC
 * handler for setWifiAccessPoint with the other value.
 *
 * While the access point runs, the home screen shows it as it shows a joined
 * network: the address, and the network name in the Wi-Fi row. This file adds
 * what a joined network does not have. The header names the mode: it reads
 * "Hotspot" in the place of the cloud state and the session count, which the
 * caller leaves alone meanwhile. A row below the Wi-Fi row shows the
 * password. All calls run with LVGL owned by the caller.
 */

/* Call once after ui_init(), after jetkvm_screen_regulatory_init() (which
 * orders the menu) and after the home screen has its Wi-Fi row. */
void jetkvm_screen_access_point_init(void);

/* `enabled`: the mode is on. `password`: the password while the access point
 * runs, else NULL; the home screen names the mode and shows the row only with
 * a password. In the state after the last one with a password, the caller
 * sets the header's cloud state and session count again.
 * Returns true when the mode turned on with this call, so that the caller
 * leaves the menu for the home screen. */
bool jetkvm_screen_access_point_apply(bool enabled, const char *password);

/* The menu entry and the password row of the home screen; NULL on the
 * Ethernet board, which has no access point. */
lv_obj_t *jetkvm_screen_access_point_entry(void);
lv_obj_t *jetkvm_screen_access_point_password_row(void);
