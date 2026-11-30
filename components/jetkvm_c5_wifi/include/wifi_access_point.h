#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The parts of access point mode that need no radio: the password and the
 * channel. Independent of ESP-IDF so the host tests run the same code. */

/* "xxxx-xxxx-xxxx": 12 random characters in three groups. */
#define WIFI_ACCESS_POINT_PASSWORD_RANDOM 12U
#define WIFI_ACCESS_POINT_PASSWORD_LENGTH 14U
#define WIFI_ACCESS_POINT_PASSWORD_CAPACITY (WIFI_ACCESS_POINT_PASSWORD_LENGTH + 1U)

/* Make the password from 12 random bytes. Its characters are the lowercase
 * letters and digits that a reader of the display cannot mix up: no i, l, o,
 * 0 or 1. It also has no m or w: they are the widest letters, and a password
 * of them does not fit one line of the display. 29 characters in 12 places
 * give 58 bits. */
void wifi_access_point_password(const uint8_t random[WIFI_ACCESS_POINT_PASSWORD_RANDOM],
                                char password[WIFI_ACCESS_POINT_PASSWORD_CAPACITY]);

/* True for a text that wifi_access_point_password can make. */
bool wifi_access_point_password_valid(const char *password);

/* An access point that a scan saw. */
typedef struct {
    uint8_t channel;
    int8_t rssi;
} wifi_access_point_neighbor_t;

/* The 2.4 GHz channel for the access point: of 1, 6 and 11, the one with the
 * least traffic from the neighbors, the lowest of them when equal. A
 * neighbor counts on each of these channels that its 20 MHz signal overlaps
 * (up to 4 channels away), and a strong neighbor counts more than a weak
 * one. Neighbors on 5 GHz do not count. */
uint8_t wifi_access_point_channel(const wifi_access_point_neighbor_t *neighbors, size_t count);
