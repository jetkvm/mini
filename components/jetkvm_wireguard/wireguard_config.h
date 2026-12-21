#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jetkvm_control.h"

#define WIREGUARD_DEFAULT_PORT 51820U
#define WIREGUARD_DEFAULT_MTU 1420U
#define WIREGUARD_DEFAULT_KEEPALIVE 25U

typedef struct {
    uint32_t address; /* Host byte order. */
    uint8_t length;
} wireguard_prefix_t;

/* "10.8.0.5/24", or an address alone, which is a /32. */
bool wireguard_parse_prefix(const char *text, wireguard_prefix_t *prefix);
uint32_t wireguard_prefix_mask(uint8_t length);
/* "host[:port]"; the port is WIREGUARD_DEFAULT_PORT without one. `host` takes
 * JETKVM_WIREGUARD_ENDPOINT_CAPACITY bytes. */
bool wireguard_split_endpoint(const char *endpoint, char *host, uint16_t *port);
/* A WireGuard key: base64 of 32 bytes that are not all zero. */
bool wireguard_parse_key(const char *text, uint8_t key[32]);

/* Reads a file in the wg-quick format. Options that the device does not use
 * are skipped. IPv6 addresses and ranges are left out and reported. The result
 * is not validated. `error` holds JETKVM_WIREGUARD_ERROR_CAPACITY bytes, here
 * and below. */
bool wireguard_config_parse(const char *text, jetkvm_wireguard_config_t *config,
                            bool *ipv6_left_out, char *error);
/* Checks each value that is set and, for an enabled configuration, that all
 * that the tunnel needs is there. Writes the values in one form: ranges with
 * the host bits cleared, endpoints with a port. */
bool wireguard_config_validate(jetkvm_wireguard_config_t *config, char *error);
void wireguard_config_mask(jetkvm_wireguard_config_t *config);
/* Puts the stored keys back in the place of masks. The public key of a peer
 * tells which stored preshared key is its own. */
bool wireguard_config_unmask(jetkvm_wireguard_config_t *config,
                             const jetkvm_wireguard_config_t *stored, char *error);
