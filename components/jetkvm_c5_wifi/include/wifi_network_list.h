#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Saved station networks, independent of ESP-IDF so the host tests can run
 * the same code. The list is stored as one NVS blob. */

#define WIFI_NETWORK_LIST_MAX 8U
#define WIFI_NETWORK_LIST_VERSION 1U
#define WIFI_NETWORK_SSID_MAX 32U
#define WIFI_NETWORK_PASSWORD_MAX 64U

typedef struct {
    uint8_t ssid[WIFI_NETWORK_SSID_MAX];
    uint8_t ssid_len;
    uint8_t password[WIFI_NETWORK_PASSWORD_MAX];
    uint8_t password_len;
    /* The two flags share one stored byte, `joined` in bit 0. Firmware
     * before `joined` wrote 0 in it, so its records count as not joined
     * until their next join. Firmware before `hidden` (0.5.24 and older)
     * wrote 0 or 1, and reads any value other than 0 as joined. */
    /* 1 once the station has joined the network with this password. */
    uint8_t joined : 1;
    /* 1 when the network's APs do not send its name (see
     * wifi_network_list_note_scan), or after a join to it that the last
     * scan did not name; offline, the device asks for it by name. */
    uint8_t hidden : 1;
} wifi_saved_network_t;

typedef struct {
    uint8_t version;
    uint8_t count;
    wifi_saved_network_t items[WIFI_NETWORK_LIST_MAX];
} wifi_network_list_t;

typedef enum {
    WIFI_NETWORK_LIST_OK = 0,
    WIFI_NETWORK_LIST_INVALID,
    WIFI_NETWORK_LIST_FULL,
    WIFI_NETWORK_LIST_NOT_FOUND,
    WIFI_NETWORK_LIST_LAST_NETWORK,
} wifi_network_list_result_t;

/** How an AP authenticates, as far as a saved network cares: a network
 *  saved without a password joins OPEN APs, one with a password joins PSK
 *  APs, and no saved network joins OTHER (WEP, Enterprise, WAPI). */
typedef enum {
    WIFI_NETWORK_SECURITY_OPEN = 0,
    WIFI_NETWORK_SECURITY_PSK,
    WIFI_NETWORK_SECURITY_OTHER,
} wifi_network_security_t;

/** One access point from a scan. `ssid` is NUL-padded as in wifi_ap_record_t. */
typedef struct {
    uint8_t ssid[WIFI_NETWORK_SSID_MAX + 1U];
    uint8_t bssid[6];
    int8_t rssi;
    uint8_t channel;
    wifi_network_security_t security;
} wifi_network_seen_t;

/** True when a network saved with (or without) a password can join an AP
 *  with this security. */
bool wifi_network_security_matches(wifi_network_security_t security, bool has_password);

typedef struct {
    uint8_t index;   /* into wifi_network_list_t.items */
    int8_t rssi;     /* strongest matching AP */
    uint8_t channel; /* channel of that AP */
    /* Channel of the strongest matching AP on the other band (2.4 GHz is
     * channel 1 to 14, 5 GHz above 14), 0 when the scan saw none there. */
    uint8_t other_band_channel;
} wifi_network_candidate_t;

void wifi_network_list_init(wifi_network_list_t *list);

/** Open networks have no password; WPA needs 8-63 characters or 64 hex digits. */
bool wifi_network_password_valid(const uint8_t *password, size_t length);

/** Index of the entry with this exact SSID, or -1. */
int wifi_network_list_find(const wifi_network_list_t *list,
                           const uint8_t *ssid, size_t ssid_len);

/** Add a network or replace the password of the one with this SSID. The
 *  entry stays `joined` only when the password does not change; it stays
 *  `hidden` also with a new password. */
wifi_network_list_result_t wifi_network_list_upsert(
    wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len,
    const uint8_t *password, size_t password_len);

/** Record that the station joined a network with this password. Returns true
 *  when that changed the list: the network is saved with this password and
 *  was not `joined`. */
bool wifi_network_list_set_joined(
    wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len,
    const uint8_t *password, size_t password_len);

/** True for a password that has not joined its network before: there is a
 *  password, and it is not the one of a saved network that is `joined`. */
bool wifi_network_list_password_unproven(
    const wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len,
    const uint8_t *password, size_t password_len);

/** Remove a network. The last network cannot be removed. */
wifi_network_list_result_t wifi_network_list_remove(
    wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len);

/** Remove a network, also the last one. BLE setup does this: the device has
 *  a setup device connected then, and with no network it enters setup mode. */
wifi_network_list_result_t wifi_network_list_forget(
    wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len);

/**
 * Saved networks the scan saw, strongest first. Each appears once, with the
 * RSSI and channel of its strongest AP whose security matches the saved
 * network (a password, or open), and the channel of its strongest such AP on
 * the other band. Returns the number written to `out`.
 */
size_t wifi_network_list_candidates(const wifi_network_list_t *list,
                                    const wifi_network_seen_t *seen,
                                    size_t seen_count,
                                    wifi_network_candidate_t *out,
                                    size_t out_capacity);

/**
 * Record what a scan that asked for no name shows about hidden networks. A
 * saved network that an AP of the scan names is not `hidden`. The network
 * the station is joined to (`joined_ssid`, through the AP `joined_bssid`;
 * NULL when it is not) is `hidden` when the scan lists that AP without a
 * name and no AP names the network. `joined_seen` (may be NULL) tells if
 * the scan listed that AP. Returns true when the list changed.
 */
bool wifi_network_list_note_scan(wifi_network_list_t *list,
                                 const wifi_network_seen_t *seen, size_t seen_count,
                                 const uint8_t *joined_ssid, size_t joined_ssid_len,
                                 const uint8_t joined_bssid[6], bool *joined_seen);

/** Load a stored blob. Returns false (and an empty list) for a bad blob. */
bool wifi_network_list_decode(wifi_network_list_t *list, const void *blob,
                              size_t length);

/**
 * Build a one-entry list from the single-network record of older firmware
 * (the SSID and password arrays of wifi_sta_config_t, NUL-padded).
 */
bool wifi_network_list_from_legacy(wifi_network_list_t *list,
                                   const uint8_t ssid[WIFI_NETWORK_SSID_MAX],
                                   const uint8_t password[WIFI_NETWORK_PASSWORD_MAX]);
