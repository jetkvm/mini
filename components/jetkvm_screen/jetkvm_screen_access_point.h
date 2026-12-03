#pragma once

#include <stdbool.h>
#include <stdint.h>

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
 * password.
 *
 * The home screen can also show a QR code that a phone's camera reads to
 * join the access point. The code takes the place of the rows below the
 * header, which stays. The button code opens and closes it
 * (jetkvm_screen_buttons.c), and it closes when a device joins. All calls run
 * with LVGL owned by the caller.
 */

/* Room for the text of the QR code with the longest name, with each of its
 * 32 bytes escaped, and the password. */
#define JETKVM_SCREEN_ACCESS_POINT_QR_TEXT_CAPACITY 120U

/* Call once after ui_init(), after jetkvm_screen_regulatory_init() (which
 * orders the menu) and after the home screen has its Wi-Fi row. */
void jetkvm_screen_access_point_init(void);

/* `enabled`: the mode is on. `ssid` and `password`: the name and the password
 * while the access point runs, else NULL; the home screen names the mode and
 * shows the row only with a password. `stations`: the devices that have
 * joined; the QR code closes when one more has. In the state after the last
 * one with a password, the caller sets the header's cloud state and session
 * count again, and the QR code closes.
 * Returns true when the mode turned on with this call, so that the caller
 * leaves the menu for the home screen. */
bool jetkvm_screen_access_point_apply(bool enabled, const char *ssid, const char *password,
                                      uint8_t stations);

/* The home screen shows the access point: its QR code can open. */
bool jetkvm_screen_access_point_runs(void);

/* Puts the QR code in the place of the home screen's rows, or the rows back.
 * The code opens only while the access point runs. */
void jetkvm_screen_access_point_qr_show(bool shown);
bool jetkvm_screen_access_point_qr_shown(void);

/* What the QR code holds: the Wi-Fi network text that phone cameras read,
 * WIFI:T:WPA;S:<name>;P:<password>;; with a backslash before each of
 * \ ; , : " in the name and the password. Empty on the Ethernet board. */
void jetkvm_screen_access_point_qr_text(const char *ssid, const char *password,
                                        char text[JETKVM_SCREEN_ACCESS_POINT_QR_TEXT_CAPACITY]);

/* The menu entry, the password row of the home screen and the area of the QR
 * code; NULL on the Ethernet board, which has no access point. */
lv_obj_t *jetkvm_screen_access_point_entry(void);
lv_obj_t *jetkvm_screen_access_point_password_row(void);
lv_obj_t *jetkvm_screen_access_point_qr_area(void);
