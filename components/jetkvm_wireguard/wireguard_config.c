#include "wireguard_config.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static bool fail(char *error, const char *format, ...) __attribute__((format(printf, 2, 3)));
static bool fail(char *error, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(error, JETKVM_WIREGUARD_ERROR_CAPACITY, format, arguments);
    va_end(arguments);
    return false;
}

uint32_t wireguard_prefix_mask(uint8_t length)
{
    return length ? UINT32_MAX << (32U - length) : 0U;
}

/* Digits only, so that "+1", " 1" and "0x1" are refused. */
static bool parse_number(const char *text, size_t size, uint32_t maximum, uint32_t *value)
{
    if (!size || size > 5U) return false;
    uint32_t parsed = 0;
    for (size_t i = 0; i < size; ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
        parsed = parsed * 10U + (uint32_t)(text[i] - '0');
    }
    if (parsed > maximum) return false;
    *value = parsed;
    return true;
}

bool wireguard_parse_prefix(const char *text, wireguard_prefix_t *prefix)
{
    const char *slash = strchr(text, '/');
    const char *cursor = text, *end = slash ? slash : text + strlen(text);
    uint32_t address = 0, length = 32;
    for (unsigned i = 0; i < 4U; ++i) {
        size_t size = 0;
        while (cursor + size < end && cursor[size] != '.') ++size;
        uint32_t octet;
        if (size > 3U || (size > 1U && cursor[0] == '0') ||
            !parse_number(cursor, size, 255U, &octet)) return false;
        address = address << 8 | octet;
        cursor += size;
        if (i < 3U && (cursor == end || *cursor++ != '.')) return false;
    }
    if (cursor != end || (slash && !parse_number(slash + 1, strlen(slash + 1), 32U, &length)))
        return false;
    *prefix = (wireguard_prefix_t){.address = address, .length = (uint8_t)length};
    return true;
}

static void format_prefix(const wireguard_prefix_t *prefix,
                          char text[JETKVM_WIREGUARD_PREFIX_CAPACITY])
{
    snprintf(text, JETKVM_WIREGUARD_PREFIX_CAPACITY, "%u.%u.%u.%u/%u",
             (uint8_t)(prefix->address >> 24), (uint8_t)(prefix->address >> 16),
             (uint8_t)(prefix->address >> 8), (uint8_t)prefix->address, prefix->length);
}

bool wireguard_split_endpoint(const char *endpoint, char *host, uint16_t *port)
{
    const char *colon = strrchr(endpoint, ':');
    size_t size = colon ? (size_t)(colon - endpoint) : strlen(endpoint);
    uint32_t number = WIREGUARD_DEFAULT_PORT;
    if (!size || size >= JETKVM_WIREGUARD_ENDPOINT_CAPACITY ||
        (colon && (!parse_number(colon + 1, strlen(colon + 1), UINT16_MAX, &number) || !number)))
        return false;
    for (size_t i = 0; i < size; ++i) {
        char c = endpoint[i];
        if (!isalnum((unsigned char)c) && c != '.' && c != '-' && c != '_') return false;
    }
    memcpy(host, endpoint, size);
    host[size] = '\0';
    *port = (uint16_t)number;
    return true;
}

static int base64_value(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

bool wireguard_parse_key(const char *text, uint8_t key[32])
{
    if (strlen(text) != 44U || text[43] != '=') return false;
    uint32_t bits = 0;
    unsigned held = 0, used = 0;
    uint8_t any = 0;
    for (unsigned i = 0; i < 43U; ++i) {
        int value = base64_value(text[i]);
        if (value < 0) return false;
        bits = bits << 6 | (uint32_t)value;
        held += 6U;
        if (held >= 8U) {
            held -= 8U;
            key[used] = (uint8_t)(bits >> held);
            any |= key[used++];
        }
    }
    /* Two bits are left over. A key that sets them is a typing error. */
    return any && !(bits & 3U);
}

static bool is_ipv6(const char *text)
{
    return strchr(text, ':') != NULL;
}

typedef struct {
    const char *text;
    size_t size;
} span_t;

static span_t trim(span_t span)
{
    while (span.size && isspace((unsigned char)span.text[0])) ++span.text, --span.size;
    while (span.size && isspace((unsigned char)span.text[span.size - 1U])) --span.size;
    return span;
}

static bool equals(span_t span, const char *word)
{
    return span.size == strlen(word) && strncasecmp(span.text, word, span.size) == 0;
}

static bool copy(span_t span, char *output, size_t capacity)
{
    if (span.size >= capacity) return false;
    memcpy(output, span.text, span.size);
    output[span.size] = '\0';
    return true;
}

static bool next_item(span_t *list, span_t *item)
{
    while (list->size) {
        const char *comma = memchr(list->text, ',', list->size);
        size_t size = comma ? (size_t)(comma - list->text) : list->size;
        *item = trim((span_t){list->text, size});
        size_t used = comma ? size + 1U : size;
        list->text += used;
        list->size -= used;
        if (item->size) return true;
    }
    return false;
}

static bool interface_option(jetkvm_wireguard_config_t *config, span_t key, span_t value,
                             unsigned line, bool *ipv6_left_out, char *error)
{
    static const char *const ignored[] = {"dns", "table", "fwmark", "saveconfig",
                                          "preup", "postup", "predown", "postdown"};
    uint32_t number;
    if (equals(key, "privatekey"))
        return copy(value, config->private_key, sizeof(config->private_key)) ||
            fail(error, "line %u: PrivateKey is not a valid WireGuard key", line);
    if (equals(key, "address")) {
        for (span_t item; next_item(&value, &item);) {
            char text[64];
            if (!copy(item, text, sizeof(text)))
                return fail(error, "line %u: Address is not a valid IP address", line);
            if (is_ipv6(text)) {
                *ipv6_left_out = true;
                continue;
            }
            if (config->address[0])
                return fail(error, "line %u: only one IPv4 address is supported", line);
            if (!copy(item, config->address, sizeof(config->address)))
                return fail(error, "line %u: Address is not a valid IP address", line);
        }
        return true;
    }
    if (equals(key, "listenport")) {
        if (!parse_number(value.text, value.size, UINT16_MAX, &number))
            return fail(error, "line %u: ListenPort must be a number", line);
        config->listen_port = (uint16_t)number;
        return true;
    }
    if (equals(key, "mtu")) {
        if (!parse_number(value.text, value.size, UINT16_MAX, &number))
            return fail(error, "line %u: MTU must be a number", line);
        config->mtu = (uint16_t)number;
        return true;
    }
    for (size_t i = 0; i < sizeof(ignored) / sizeof(ignored[0]); ++i)
        if (equals(key, ignored[i])) return true;
    return fail(error, "line %u: unknown option %.*s", line, (int)(key.size < 40U ? key.size : 40U),
                key.text);
}

static bool peer_option(jetkvm_wireguard_peer_t *peer, span_t key, span_t value, unsigned line,
                        bool *ipv6_left_out, bool *keepalive_given, char *error)
{
    uint32_t number = 0;
    if (equals(key, "publickey"))
        return copy(value, peer->public_key, sizeof(peer->public_key)) ||
            fail(error, "line %u: PublicKey is not a valid WireGuard key", line);
    if (equals(key, "presharedkey"))
        return copy(value, peer->preshared_key, sizeof(peer->preshared_key)) ||
            fail(error, "line %u: PresharedKey is not a valid WireGuard key", line);
    if (equals(key, "endpoint")) {
        if (value.size && value.text[0] == '[')
            return fail(error, "line %u: IPv6 endpoints are not supported", line);
        return copy(value, peer->endpoint, sizeof(peer->endpoint)) ||
            fail(error, "line %u: Endpoint is too long", line);
    }
    if (equals(key, "allowedips")) {
        for (span_t item; next_item(&value, &item);) {
            char text[64];
            if (!copy(item, text, sizeof(text)))
                return fail(error, "line %u: AllowedIPs has an invalid IP range", line);
            if (is_ipv6(text)) {
                *ipv6_left_out = true;
                continue;
            }
            if (peer->allowed_ip_count == JETKVM_WIREGUARD_ALLOWED_IPS_MAX)
                return fail(error, "line %u: at most %u IPv4 ranges for each peer are supported",
                            line, JETKVM_WIREGUARD_ALLOWED_IPS_MAX);
            if (!copy(item, peer->allowed_ips[peer->allowed_ip_count], sizeof(peer->allowed_ips[0])))
                return fail(error, "line %u: AllowedIPs has an invalid IP range", line);
            ++peer->allowed_ip_count;
        }
        return true;
    }
    if (equals(key, "persistentkeepalive")) {
        if (!equals(value, "off") && !parse_number(value.text, value.size, UINT16_MAX, &number))
            return fail(error, "line %u: PersistentKeepalive must be a number", line);
        peer->persistent_keepalive = (uint16_t)number;
        *keepalive_given = true;
        return true;
    }
    return fail(error, "line %u: unknown option %.*s", line, (int)(key.size < 40U ? key.size : 40U),
                key.text);
}

bool wireguard_config_parse(const char *text, jetkvm_wireguard_config_t *config,
                            bool *ipv6_left_out, char *error)
{
    enum { OUTSIDE, INTERFACE, PEER } section = OUTSIDE;
    bool saw_interface = false, keepalive_given[JETKVM_WIREGUARD_PEERS_MAX] = {false};
    unsigned line = 0;
    memset(config, 0, sizeof(*config));
    *ipv6_left_out = false;
    /* Editors on Windows start a text file with this mark. */
    if (strncmp(text, "\xef\xbb\xbf", 3) == 0) text += 3;
    while (*text) {
        size_t size = strcspn(text, "\n");
        span_t content = {text, size};
        text += size + (text[size] ? 1U : 0U);
        ++line;
        const char *comment = memchr(content.text, '#', content.size);
        if (comment) content.size = (size_t)(comment - content.text);
        content = trim(content);
        if (!content.size) continue;

        if (content.text[0] == '[' && content.text[content.size - 1U] == ']') {
            span_t name = trim((span_t){content.text + 1, content.size - 2U});
            if (equals(name, "interface")) {
                section = INTERFACE;
                saw_interface = true;
            } else if (equals(name, "peer")) {
                if (config->peer_count == JETKVM_WIREGUARD_PEERS_MAX)
                    return fail(error, "line %u: at most %u peers are supported", line,
                                JETKVM_WIREGUARD_PEERS_MAX);
                section = PEER;
                ++config->peer_count;
            } else {
                return fail(error, "line %u: unknown section [%.*s]", line,
                            (int)(name.size < 40U ? name.size : 40U), name.text);
            }
            continue;
        }

        const char *equal = memchr(content.text, '=', content.size);
        if (!equal) return fail(error, "line %u: expected key = value", line);
        span_t key = trim((span_t){content.text, (size_t)(equal - content.text)});
        span_t value = trim((span_t){equal + 1,
                                     content.size - (size_t)(equal + 1 - content.text)});
        if (section == OUTSIDE)
            return fail(error, "line %u: option outside of an [Interface] or [Peer] section", line);
        bool read = section == INTERFACE ?
            interface_option(config, key, value, line, ipv6_left_out, error) :
            peer_option(&config->peers[config->peer_count - 1U], key, value, line,
                        ipv6_left_out, &keepalive_given[config->peer_count - 1U], error);
        if (!read) return false;
    }
    if (!saw_interface && !config->peer_count)
        return fail(error, "no [Interface] or [Peer] section found");
    if (*ipv6_left_out && !config->address[0])
        return fail(error, "the Mini needs an IPv4 address in the VPN");
    /* Most VPN servers cannot reach the device first: a router in between
     * forgets the way to a tunnel that stays silent. */
    for (size_t i = 0; i < config->peer_count; ++i) {
        jetkvm_wireguard_peer_t *peer = &config->peers[i];
        if (peer->endpoint[0] && !keepalive_given[i])
            peer->persistent_keepalive = WIREGUARD_DEFAULT_KEEPALIVE;
    }
    return true;
}

static bool terminated(const char *text, size_t capacity)
{
    return memchr(text, 0, capacity) != NULL;
}

static bool validate_peer(jetkvm_wireguard_peer_t *peer, unsigned number, bool enabled, char *error)
{
    uint8_t key[32];
    if (!terminated(peer->name, sizeof(peer->name)) ||
        !terminated(peer->public_key, sizeof(peer->public_key)) ||
        !terminated(peer->preshared_key, sizeof(peer->preshared_key)) ||
        !terminated(peer->endpoint, sizeof(peer->endpoint)) ||
        peer->allowed_ip_count > JETKVM_WIREGUARD_ALLOWED_IPS_MAX)
        return fail(error, "peer %u: invalid settings", number);
    if (!wireguard_parse_key(peer->public_key, key))
        return fail(error, "peer %u: public key is not a valid WireGuard key", number);
    if (peer->preshared_key[0]) {
        bool valid = wireguard_parse_key(peer->preshared_key, key);
        memset(key, 0, sizeof(key));
        if (!valid)
            return fail(error, "peer %u: preshared key is not a valid WireGuard key", number);
    }
    if (peer->endpoint[0]) {
        char host[JETKVM_WIREGUARD_ENDPOINT_CAPACITY], text[sizeof(host) + 6U];
        uint16_t port;
        if (!wireguard_split_endpoint(peer->endpoint, host, &port) ||
            snprintf(text, sizeof(text), "%s:%u", host, port) >= (int)sizeof(peer->endpoint))
            return fail(error, "peer %u: endpoint must be a host name or an IPv4 address, "
                        "optionally with a port, such as vpn.example.com:51820", number);
        strcpy(peer->endpoint, text);
    }
    for (size_t i = 0; i < peer->allowed_ip_count; ++i) {
        wireguard_prefix_t range;
        if (!terminated(peer->allowed_ips[i], sizeof(peer->allowed_ips[i])) ||
            !wireguard_parse_prefix(peer->allowed_ips[i], &range))
            return fail(error, "peer %u: allowed IP %u is not a valid IPv4 range", number,
                        (unsigned)i + 1U);
        range.address &= wireguard_prefix_mask(range.length);
        format_prefix(&range, peer->allowed_ips[i]);
    }
    if (enabled && !peer->allowed_ip_count)
        return fail(error, "peer %u: at least one allowed IPv4 range is required", number);
    return true;
}

bool wireguard_config_validate(jetkvm_wireguard_config_t *config, char *error)
{
    uint8_t key[32];
    if (!terminated(config->private_key, sizeof(config->private_key)) ||
        !terminated(config->address, sizeof(config->address)) ||
        config->peer_count > JETKVM_WIREGUARD_PEERS_MAX) return fail(error, "invalid settings");
    if (config->private_key[0]) {
        bool valid = wireguard_parse_key(config->private_key, key);
        memset(key, 0, sizeof(key));
        if (!valid) return fail(error, "private key is not a valid WireGuard key");
    }
    if (config->address[0]) {
        wireguard_prefix_t address;
        if (!wireguard_parse_prefix(config->address, &address))
            return fail(error, "address %s is not a valid IPv4 address", config->address);
        /* 0/8, loopback, multicast and reserved addresses name no host. */
        uint32_t first = address.address >> 24;
        if (first == 0U || first == 127U || first >= 224U)
            return fail(error, "address %s cannot be used in a VPN", config->address);
        format_prefix(&address, config->address);
    }
    if (config->mtu && (config->mtu < 1280U || config->mtu > 1500U))
        return fail(error, "MTU must be between 1280 and 1500");
    for (size_t i = 0; i < config->peer_count; ++i) {
        if (!validate_peer(&config->peers[i], (unsigned)i + 1U, config->enabled, error))
            return false;
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(config->peers[i].public_key, config->peers[j].public_key))
                return fail(error, "peer %u: another peer has the same public key",
                            (unsigned)i + 1U);
    }
    if (!config->enabled) return true;
    if (!config->private_key[0]) return fail(error, "the config has no PrivateKey");
    if (!config->address[0]) return fail(error, "the config has no Address");
    if (!config->peer_count) return fail(error, "the config has no [Peer] section");
    return true;
}

void wireguard_config_mask(jetkvm_wireguard_config_t *config)
{
    char *keys[JETKVM_WIREGUARD_PEERS_MAX + 1U] = {config->private_key};
    for (size_t i = 0; i < config->peer_count; ++i) keys[i + 1U] = config->peers[i].preshared_key;
    for (size_t i = 0; i <= config->peer_count; ++i) {
        if (!keys[i][0]) continue;
        memset(keys[i], 0, JETKVM_WIREGUARD_KEY_CAPACITY);
        strcpy(keys[i], JETKVM_WIREGUARD_SECRET_MASK);
    }
}

bool wireguard_config_unmask(jetkvm_wireguard_config_t *config,
                             const jetkvm_wireguard_config_t *stored, char *error)
{
    if (!strcmp(config->private_key, JETKVM_WIREGUARD_SECRET_MASK))
        memcpy(config->private_key, stored->private_key, sizeof(config->private_key));
    for (size_t i = 0; i < config->peer_count; ++i) {
        jetkvm_wireguard_peer_t *peer = &config->peers[i];
        if (strcmp(peer->preshared_key, JETKVM_WIREGUARD_SECRET_MASK)) continue;
        const jetkvm_wireguard_peer_t *match = NULL;
        for (size_t j = 0; j < stored->peer_count; ++j)
            if (stored->peers[j].preshared_key[0] &&
                !strcmp(peer->public_key, stored->peers[j].public_key)) match = &stored->peers[j];
        if (!match)
            return fail(error, "peer %u: the public key changed, so enter the preshared key "
                        "again or clear it", (unsigned)i + 1U);
        memcpy(peer->preshared_key, match->preshared_key, sizeof(peer->preshared_key));
    }
    return true;
}
