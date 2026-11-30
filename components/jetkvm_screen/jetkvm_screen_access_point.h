#pragma once

#include <stdbool.h>

#include "lvgl.h"

/*
 * Access point mode on the Wi-Fi board: the device runs its own Wi-Fi network
 * for use where there is no network to join.
 *
 * Menu > Access Point turns the mode on and off. The entry follows
 * Regulatory, is on the menu in every state of the device and reads "Access
 * Point: Off" or "Access Point: On"; accepting it asks the screen's RPC
 * handler for setWifiAccessPoint with the other value.
 *
 * While the mode is on, the Access Point page takes the place of the home
 * screen: it shows the network name, the password and the address to open in
 * a browser, and below them whether the access point runs and how many
 * devices have joined. The generated UI has no such page, so this file
 * builds it with the About page's styles. All calls run with LVGL owned by
 * the caller.
 */

/* Call once after ui_init() and jetkvm_screen_regulatory_init(), which
 * orders the menu. */
void jetkvm_screen_access_point_init(void);

/* The state of the mode: `enabled` while it is on, `active` once the access
 * point runs. Returns true when the mode turned on with this call, so that
 * the caller shows the page. */
bool jetkvm_screen_access_point_apply(bool enabled, bool active, const char *ssid,
                                      const char *password, const char *address,
                                      unsigned stations);

/* The menu entry and the page; NULL on the Ethernet board, which has no
 * access point. */
lv_obj_t *jetkvm_screen_access_point_entry(void);
lv_obj_t *jetkvm_screen_access_point_screen(void);
