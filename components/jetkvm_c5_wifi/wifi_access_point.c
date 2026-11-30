#include "wifi_access_point.h"

#include <string.h>

static const char alphabet[] = "abcdefghjknpqrstuvxyz23456789";
#define ALPHABET_SIZE (sizeof(alphabet) - 1U)
#define GROUP 4U

void wifi_access_point_password(const uint8_t random[WIFI_ACCESS_POINT_PASSWORD_RANDOM],
                                char password[WIFI_ACCESS_POINT_PASSWORD_CAPACITY])
{
    size_t at = 0;
    for (size_t i = 0; i < WIFI_ACCESS_POINT_PASSWORD_RANDOM; ++i) {
        if (i > 0U && i % GROUP == 0U) password[at++] = '-';
        password[at++] = alphabet[random[i] % ALPHABET_SIZE];
    }
    password[at] = '\0';
}

bool wifi_access_point_password_valid(const char *password)
{
    if (password == NULL || strlen(password) != WIFI_ACCESS_POINT_PASSWORD_LENGTH) return false;
    for (size_t i = 0; i < WIFI_ACCESS_POINT_PASSWORD_LENGTH; ++i) {
        const bool separator = i % (GROUP + 1U) == GROUP;
        if (separator ? password[i] != '-' : strchr(alphabet, password[i]) == NULL) return false;
    }
    return true;
}

uint8_t wifi_access_point_channel(const wifi_access_point_neighbor_t *neighbors, size_t count)
{
    static const uint8_t choices[] = {1U, 6U, 11U};
    uint8_t best = choices[0];
    unsigned best_load = 0;
    for (size_t c = 0; c < sizeof(choices) / sizeof(choices[0]); ++c) {
        unsigned load = 0;
        for (size_t i = 0; neighbors != NULL && i < count; ++i) {
            const uint8_t channel = neighbors[i].channel;
            if (channel == 0U || channel > 14U) continue;
            const unsigned distance = channel > choices[c] ? (unsigned)(channel - choices[c]) :
                                                             (unsigned)(choices[c] - channel);
            if (distance > 4U) continue;
            load += neighbors[i].rssi >= -60 ? 4U : neighbors[i].rssi >= -75 ? 2U : 1U;
        }
        if (c == 0U || load < best_load) {
            best = choices[c];
            best_load = load;
        }
    }
    return best;
}
