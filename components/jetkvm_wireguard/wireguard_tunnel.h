#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jetkvm_control.h"
#include "lwip/ip_addr.h"
#include "lwip/udp.h"

/* The tunnel's network interface. One task owns the tunnel and makes every
 * call but wireguard_tunnel_stop() and the two on the address. */

typedef struct {
    /* 0 until the peer has an address. */
    uint32_t endpoint; /* Network byte order. */
    uint16_t port;
    /* The session that carries data, or false. */
    bool has_session;
    uint32_t session_age_ms;
    uint64_t rx_bytes, tx_bytes;
} wireguard_tunnel_peer_t;

/* `config` is a validated, enabled configuration. The UDP socket gives each
 * datagram to `on_datagram` on the TCP/IP thread, which hands it to the owner
 * for wireguard_tunnel_receive(). */
bool wireguard_tunnel_start(const jetkvm_wireguard_config_t *config, udp_recv_fn on_datagram);
/* On the TCP/IP thread, after the packets that the tunnel gave to lwIP. */
void wireguard_tunnel_stop(void);
/* Takes the packet. */
void wireguard_tunnel_receive(struct pbuf *packet, const ip_addr_t *from, uint16_t port);
/* Handshakes, rekeys and keepalives; about every 400 ms. */
void wireguard_tunnel_periodic(void);
/* Sends the peer's packets to this address and starts a handshake. */
void wireguard_tunnel_connect(size_t peer, const ip_addr_t *endpoint, uint16_t port);
bool wireguard_tunnel_peer(size_t peer, wireguard_tunnel_peer_t *state);
uint16_t wireguard_tunnel_port(void);
bool wireguard_tunnel_address(uint8_t ipv4[4]);
/* Another interface of the device has the address of this configuration. */
bool wireguard_tunnel_address_taken(const jetkvm_wireguard_config_t *config);
