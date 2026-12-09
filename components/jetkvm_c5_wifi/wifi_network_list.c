#include "wifi_network_list.h"

#include <string.h>

/* The list is stored as a blob of this size; see wifi_network_list_decode. */
_Static_assert(sizeof(wifi_saved_network_t) == 99U, "saved network record size");

void wifi_network_list_init(wifi_network_list_t *list)
{
    memset(list, 0, sizeof(*list));
    list->version = WIFI_NETWORK_LIST_VERSION;
}

static size_t bounded_length(const uint8_t *text, size_t capacity)
{
    const uint8_t *end = memchr(text, 0, capacity);
    return end != NULL ? (size_t)(end - text) : capacity;
}

static bool is_hex_digit(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

bool wifi_network_password_valid(const uint8_t *password, size_t length)
{
    if (length == 0U) return true;
    if (password == NULL) return false;
    if (length == WIFI_NETWORK_PASSWORD_MAX) {
        for (size_t i = 0; i < length; ++i)
            if (!is_hex_digit(password[i])) return false;
        return true;
    }
    if (length < 8U || length > 63U) return false;
    for (size_t i = 0; i < length; ++i)
        if (password[i] < 0x20U || password[i] > 0x7eU) return false;
    return true;
}

static bool ssid_valid(const uint8_t *ssid, size_t ssid_len)
{
    return ssid != NULL && ssid_len > 0U && ssid_len <= WIFI_NETWORK_SSID_MAX &&
           memchr(ssid, 0, ssid_len) == NULL;
}

int wifi_network_list_find(const wifi_network_list_t *list,
                           const uint8_t *ssid, size_t ssid_len)
{
    if (!ssid_valid(ssid, ssid_len)) return -1;
    for (uint8_t i = 0; i < list->count; ++i) {
        const wifi_saved_network_t *item = &list->items[i];
        if (item->ssid_len == ssid_len && memcmp(item->ssid, ssid, ssid_len) == 0)
            return i;
    }
    return -1;
}

/* Index of the entry with this SSID and this password, or -1. */
static int find_with_password(const wifi_network_list_t *list,
                              const uint8_t *ssid, size_t ssid_len,
                              const uint8_t *password, size_t password_len)
{
    int index = wifi_network_list_find(list, ssid, ssid_len);
    if (index < 0) return -1;
    const wifi_saved_network_t *item = &list->items[index];
    if (item->password_len != password_len ||
        (password_len > 0U && memcmp(item->password, password, password_len) != 0)) {
        return -1;
    }
    return index;
}

wifi_network_list_result_t wifi_network_list_upsert(
    wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len,
    const uint8_t *password, size_t password_len)
{
    if (!ssid_valid(ssid, ssid_len) ||
        !wifi_network_password_valid(password, password_len)) {
        return WIFI_NETWORK_LIST_INVALID;
    }
    /* A new password has not joined the network. */
    int same = find_with_password(list, ssid, ssid_len, password, password_len);
    uint8_t joined = same >= 0 ? list->items[same].joined : 0U;
    int index = wifi_network_list_find(list, ssid, ssid_len);
    uint8_t hidden = index >= 0 ? list->items[index].hidden : 0U;
    if (index < 0) {
        if (list->count >= WIFI_NETWORK_LIST_MAX) return WIFI_NETWORK_LIST_FULL;
        index = list->count++;
    }
    wifi_saved_network_t *item = &list->items[index];
    memset(item, 0, sizeof(*item));
    memcpy(item->ssid, ssid, ssid_len);
    item->ssid_len = (uint8_t)ssid_len;
    if (password_len > 0U) memcpy(item->password, password, password_len);
    item->password_len = (uint8_t)password_len;
    item->joined = joined;
    item->hidden = hidden;
    return WIFI_NETWORK_LIST_OK;
}

bool wifi_network_list_set_joined(
    wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len,
    const uint8_t *password, size_t password_len)
{
    int index = find_with_password(list, ssid, ssid_len, password, password_len);
    if (index < 0 || list->items[index].joined != 0U) return false;
    list->items[index].joined = 1U;
    return true;
}

bool wifi_network_list_password_unproven(
    const wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len,
    const uint8_t *password, size_t password_len)
{
    if (password_len == 0U) return false;
    int index = find_with_password(list, ssid, ssid_len, password, password_len);
    return index < 0 || list->items[index].joined == 0U;
}

wifi_network_list_result_t wifi_network_list_remove(
    wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len)
{
    int index = wifi_network_list_find(list, ssid, ssid_len);
    if (index < 0) return WIFI_NETWORK_LIST_NOT_FOUND;
    if (list->count == 1U) return WIFI_NETWORK_LIST_LAST_NETWORK;
    return wifi_network_list_forget(list, ssid, ssid_len);
}

wifi_network_list_result_t wifi_network_list_forget(
    wifi_network_list_t *list, const uint8_t *ssid, size_t ssid_len)
{
    int index = wifi_network_list_find(list, ssid, ssid_len);
    if (index < 0) return WIFI_NETWORK_LIST_NOT_FOUND;
    memmove(&list->items[index], &list->items[index + 1],
            (size_t)(list->count - 1U - (uint8_t)index) * sizeof(list->items[0]));
    --list->count;
    memset(&list->items[list->count], 0, sizeof(list->items[0]));
    return WIFI_NETWORK_LIST_OK;
}

bool wifi_network_security_matches(wifi_network_security_t security, bool has_password)
{
    return has_password ? security == WIFI_NETWORK_SECURITY_PSK
                        : security == WIFI_NETWORK_SECURITY_OPEN;
}

size_t wifi_network_list_candidates(const wifi_network_list_t *list,
                                    const wifi_network_seen_t *seen,
                                    size_t seen_count,
                                    wifi_network_candidate_t *out,
                                    size_t out_capacity)
{
    bool visible[WIFI_NETWORK_LIST_MAX] = {false};
    int8_t best[WIFI_NETWORK_LIST_MAX];
    uint8_t channel[WIFI_NETWORK_LIST_MAX];
    /* Strongest AP per band: [0] 2.4 GHz, [1] 5 GHz. */
    bool band_visible[WIFI_NETWORK_LIST_MAX][2] = {{false}};
    int8_t band_best[WIFI_NETWORK_LIST_MAX][2];
    uint8_t band_channel[WIFI_NETWORK_LIST_MAX][2];
    for (size_t i = 0; i < seen_count; ++i) {
        size_t len = bounded_length(seen[i].ssid, WIFI_NETWORK_SSID_MAX);
        int index = wifi_network_list_find(list, seen[i].ssid, len);
        if (index < 0) continue;
        /* An AP with the saved name but other security cannot be joined with
         * the saved password (or its absence). */
        if (!wifi_network_security_matches(seen[i].security,
                                           list->items[index].password_len > 0U)) continue;
        if (!visible[index] || seen[i].rssi > best[index]) {
            best[index] = seen[i].rssi;
            channel[index] = seen[i].channel;
        }
        visible[index] = true;
        size_t band = seen[i].channel > 14U ? 1U : 0U;
        if (!band_visible[index][band] || seen[i].rssi > band_best[index][band]) {
            band_best[index][band] = seen[i].rssi;
            band_channel[index][band] = seen[i].channel;
        }
        band_visible[index][band] = true;
    }

    size_t count = 0;
    for (uint8_t i = 0; i < list->count && count < out_capacity; ++i) {
        if (!visible[i]) continue;
        size_t other = channel[i] > 14U ? 0U : 1U;
        uint8_t other_channel = band_visible[i][other] ? band_channel[i][other] : 0U;
        /* Insertion sort: at most eight entries. */
        size_t at = count++;
        while (at > 0U && out[at - 1U].rssi < best[i]) {
            out[at] = out[at - 1U];
            --at;
        }
        out[at] = (wifi_network_candidate_t){
            .index = i, .rssi = best[i], .channel = channel[i],
            .other_band_channel = other_channel};
    }
    return count;
}

bool wifi_network_list_note_scan(wifi_network_list_t *list,
                                 const wifi_network_seen_t *seen, size_t seen_count,
                                 const uint8_t *joined_ssid, size_t joined_ssid_len,
                                 const uint8_t joined_bssid[6], bool *joined_seen)
{
    int joined = joined_ssid != NULL && joined_bssid != NULL
                     ? wifi_network_list_find(list, joined_ssid, joined_ssid_len)
                     : -1;
    bool named[WIFI_NETWORK_LIST_MAX] = {false};
    bool found = false;
    bool nameless = false;
    for (size_t i = 0; i < seen_count; ++i) {
        size_t ssid_len = bounded_length(seen[i].ssid, WIFI_NETWORK_SSID_MAX);
        int index = wifi_network_list_find(list, seen[i].ssid, ssid_len);
        if (index >= 0) named[index] = true;
        if (joined >= 0 && memcmp(seen[i].bssid, joined_bssid, sizeof(seen[i].bssid)) == 0) {
            found = true;
            nameless |= ssid_len == 0U;
        }
    }
    if (joined_seen != NULL) *joined_seen = found;
    bool changed = false;
    for (uint8_t i = 0; i < list->count; ++i) {
        uint8_t hidden = named[i] ? 0U : i == joined && nameless ? 1U : list->items[i].hidden;
        changed |= hidden != list->items[i].hidden;
        list->items[i].hidden = hidden;
    }
    return changed;
}

bool wifi_network_list_decode(wifi_network_list_t *list, const void *blob,
                              size_t length)
{
    wifi_network_list_init(list);
    if (blob == NULL || length != sizeof(*list)) return false;
    wifi_network_list_t stored;
    memcpy(&stored, blob, sizeof(stored));
    if (stored.version != WIFI_NETWORK_LIST_VERSION ||
        stored.count > WIFI_NETWORK_LIST_MAX) {
        return false;
    }
    for (uint8_t i = 0; i < stored.count; ++i) {
        const wifi_saved_network_t *item = &stored.items[i];
        if (item->ssid_len > WIFI_NETWORK_SSID_MAX ||
            item->password_len > WIFI_NETWORK_PASSWORD_MAX ||
            wifi_network_list_upsert(list, item->ssid, item->ssid_len,
                                     item->password, item->password_len) !=
                WIFI_NETWORK_LIST_OK) {
            wifi_network_list_init(list);
            return false;
        }
        if (item->joined != 0U) {
            (void)wifi_network_list_set_joined(list, item->ssid, item->ssid_len,
                                               item->password, item->password_len);
        }
        list->items[wifi_network_list_find(list, item->ssid, item->ssid_len)].hidden =
            item->hidden;
    }
    return true;
}

bool wifi_network_list_from_legacy(wifi_network_list_t *list,
                                   const uint8_t ssid[WIFI_NETWORK_SSID_MAX],
                                   const uint8_t password[WIFI_NETWORK_PASSWORD_MAX])
{
    wifi_network_list_init(list);
    size_t ssid_len = bounded_length(ssid, WIFI_NETWORK_SSID_MAX);
    size_t password_len = bounded_length(password, WIFI_NETWORK_PASSWORD_MAX);
    return wifi_network_list_upsert(list, ssid, ssid_len, password,
                                    password_len) == WIFI_NETWORK_LIST_OK;
}
