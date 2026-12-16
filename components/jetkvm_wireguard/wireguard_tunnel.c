/* The VPN reaches the device, and the device opens nothing into the VPN. The
 * interface therefore has a /32 address: lwIP routes no traffic of the device
 * to it, whatever the allowed IPs are, and the device keeps its normal way to
 * the internet under "AllowedIPs = 0.0.0.0/0".
 *
 * lwIP sends an answer by its source address, which leads to the tunnel for
 * TCP and ping. The WebRTC socket is bound to no address, so its datagrams
 * have no source yet when lwIP looks for the route. For those the tunnel
 * remembers the hosts that sent to the device through it (route_to_host()). */
#include "wireguard_tunnel.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/dns.h"
#include "lwip/ip4.h"
#include "lwip/netif.h"
#include "lwip/prot/ip4.h"
#include "lwip/sys.h"
#include "lwip/tcpip.h"
#include "wireguard_config.h"
#include "wireguardif.h"

_Static_assert(JETKVM_WIREGUARD_PEERS_MAX <= WIREGUARD_MAX_PEERS,
               "CONFIG_ML_MAX_PEERS sizes the library's peer table for both VPNs");

#define HOSTS_MAX 16U
#define HOST_IDLE_MS 180000U

typedef struct {
    uint32_t address; /* Host byte order; 0 for a free place. */
    uint32_t seen_ms;
} host_t;

static struct netif *s_netif;
/* Guarded, as the netif, by lwIP's state (wireguardif_lwip_lock()). */
static host_t s_hosts[HOSTS_MAX];
static wireguard_prefix_t s_network;
/* Network byte order. */
static atomic_uint_least32_t s_address;

static bool in_prefix(uint32_t address, uint32_t network, uint8_t length)
{
    return ((address ^ network) & wireguard_prefix_mask(length)) == 0U;
}

/* A peer with wide allowed IPs can write any source address into a packet. Only
 * an address that a VPN gives to its hosts changes a route, so that a peer
 * cannot draw the device's traffic to a public server into the tunnel. */
static bool may_be_vpn_host(uint32_t address)
{
    return in_prefix(address, 0x0a000000U, 8) || in_prefix(address, 0xac100000U, 12) ||
        in_prefix(address, 0xc0a80000U, 16) || in_prefix(address, 0x64400000U, 10) ||
        in_prefix(address, s_network.address, s_network.length);
}

static void remember_host(uint32_t address)
{
    if (!may_be_vpn_host(address)) return;
    uint32_t now = sys_now();
    host_t *oldest = &s_hosts[0];
    for (size_t i = 0; i < HOSTS_MAX; ++i) {
        host_t *host = &s_hosts[i];
        if (host->address == address) {
            host->seen_ms = now;
            return;
        }
        if (oldest->address && (!host->address || now - host->seen_ms > now - oldest->seen_ms))
            oldest = host;
    }
    *oldest = (host_t){.address = address, .seen_ms = now};
}

static bool is_endpoint(uint32_t address)
{
    const struct wireguard_device *device = s_netif->state;
    for (size_t i = 0; device && i < JETKVM_WIREGUARD_PEERS_MAX; ++i) {
        const struct wireguard_peer *peer = &device->peers[i];
        if (peer->valid && (lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(&peer->ip))) == address ||
                            lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(&peer->connect_ip))) == address))
            return true;
    }
    return false;
}

static bool is_dns_server(uint32_t address)
{
    for (u8_t i = 0; i < DNS_MAX_SERVERS; ++i) {
        const ip_addr_t *server = dns_getserver(i);
        if (IP_IS_V4(server) && lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(server))) == address) return true;
    }
    return false;
}

static struct netif *route_to_host(uint32_t address)
{
    if (!s_netif || !address) return NULL;
    for (size_t i = 0; i < HOSTS_MAX; ++i) {
        if (s_hosts[i].address != address) continue;
        /* The tunnel's own datagrams must not go into the tunnel, and the
         * device's DNS requests keep the route of its network. */
        return sys_now() - s_hosts[i].seen_ms <= HOST_IDLE_MS && !is_endpoint(address) &&
            !is_dns_server(address) ? s_netif : NULL;
    }
    return NULL;
}

struct netif *__real_ip4_route_src_hook(const ip4_addr_t *source, const ip4_addr_t *destination);

/* ESP-IDF's routing hook (-Wl,--wrap=ip4_route_src_hook). lwIP asks it without
 * a source after no interface has the destination in its network, so a host on
 * the local network keeps its direct route. */
struct netif *__wrap_ip4_route_src_hook(const ip4_addr_t *source, const ip4_addr_t *destination)
{
    struct netif *netif = __real_ip4_route_src_hook(source, destination);
    return netif || source ? netif : route_to_host(lwip_ntohl(ip4_addr_get_u32(destination)));
}

/* A decrypted packet. WireGuard has checked the source of an IPv4 packet
 * against the peer's allowed IPs; it does not check IPv6. The caller keeps the
 * packet on an error. */
static err_t tunnel_input(struct pbuf *packet, struct netif *netif)
{
    const struct ip_hdr *header = packet->payload;
    if (packet->len < IP_HLEN || IPH_V(header) != 4 ||
        header->dest.addr != ip4_addr_get_u32(netif_ip4_addr(netif))) {
        pbuf_free(packet);
        return ERR_OK;
    }
    remember_host(lwip_ntohl(header->src.addr));
    return tcpip_input(packet, netif);
}

static bool add_peer(const jetkvm_wireguard_peer_t *peer, size_t index)
{
    uint8_t preshared_key[32];
    struct wireguardif_peer settings;
    wireguardif_peer_init(&settings);
    settings.public_key = peer->public_key;
    if (peer->preshared_key[0]) {
        if (!wireguard_parse_key(peer->preshared_key, preshared_key)) return false;
        settings.preshared_key = preshared_key;
    }
    settings.endport_port = 0;
    settings.keep_alive = peer->persistent_keepalive;
    u8_t added = WIREGUARDIF_INVALID_INDEX;
    bool ok = true;
    for (size_t i = 0; ok && i < peer->allowed_ip_count; ++i) {
        wireguard_prefix_t range;
        ok = wireguard_parse_prefix(peer->allowed_ips[i], &range);
        ip_addr_t address = IPADDR4_INIT(lwip_htonl(range.address));
        ip_addr_t mask = IPADDR4_INIT(lwip_htonl(wireguard_prefix_mask(range.length)));
        if (ok && i == 0) {
            settings.allowed_ip = address;
            settings.allowed_mask = mask;
            ok = wireguardif_add_peer(s_netif, &settings, &added) == ERR_OK && added == index;
        } else if (ok) {
            ok = wireguardif_add_allowed_ip(s_netif, added, &address, &mask) == ERR_OK;
        }
    }
    memset(preshared_key, 0, sizeof(preshared_key));
    return ok;
}

bool wireguard_tunnel_start(const jetkvm_wireguard_config_t *config, udp_recv_fn on_datagram)
{
    struct wireguardif_init_data init = {.private_key = config->private_key};
    ip4_addr_t address, mask, gateway;
    if (!wireguard_parse_prefix(config->address, &s_network)) return false;
    ip4_addr_set_u32(&address, lwip_htonl(s_network.address));
    ip4_addr_set_u32(&mask, UINT32_MAX);
    ip4_addr_set_zero(&gateway);
    struct netif *netif = calloc(1, sizeof(*netif));
    if (!netif) return false;

    bool locked = wireguardif_lwip_lock();
    struct udp_pcb *socket = udp_new();
    /* The library's own socket decrypts on the TCP/IP thread and runs the key
     * exchange there. This one gives the datagrams to the owner's task. */
    wireguardif_disable_socket_bind();
    if (!socket || udp_bind(socket, IP4_ADDR_ANY, config->listen_port) != ERR_OK ||
        !netif_add(netif, &address, &mask, &gateway, &init, wireguardif_init, tunnel_input)) {
        if (socket) udp_remove(socket);
        wireguardif_lwip_unlock(locked);
        free(netif);
        return false;
    }
    /* DSCP 46, which Wi-Fi sends in the voice class, as for Tailscale. */
    socket->tos = 0xB8;
    udp_recv(socket, on_datagram, NULL);
    ((struct wireguard_device *)netif->state)->udp_pcb = socket;
    netif->mtu = config->mtu ? config->mtu : WIREGUARD_DEFAULT_MTU;
    memset(s_hosts, 0, sizeof(s_hosts));
    s_netif = netif;
    bool complete = true;
    for (size_t i = 0; complete && i < config->peer_count; ++i)
        complete = add_peer(&config->peers[i], i);
    if (complete) {
        netif_set_up(netif);
        atomic_store(&s_address, ip4_addr_get_u32(&address));
    } else {
        wireguard_tunnel_stop();
    }
    wireguardif_lwip_unlock(locked);
    return complete;
}

void wireguard_tunnel_stop(void)
{
    struct netif *netif = s_netif;
    if (!netif) return;
    atomic_store(&s_address, 0U);
    /* netif_remove() resets the TCP connections on the address through this
     * interface, which needs its WireGuard device until then. */
    netif_set_link_down(netif);
    netif_set_down(netif);
    netif_remove(netif);
    /* Also removes the socket and erases the keys. */
    wireguardif_shutdown(netif);
    s_netif = NULL;
    free(netif);
}

void wireguard_tunnel_receive(struct pbuf *packet, const ip_addr_t *from, uint16_t port)
{
    if (!s_netif) {
        pbuf_free(packet);
        return;
    }
    wireguardif_network_rx(s_netif->state, NULL, packet, from, port);
}

void wireguard_tunnel_periodic(void)
{
    if (s_netif) wireguardif_periodic(s_netif);
}

void wireguard_tunnel_connect(size_t peer, const ip_addr_t *endpoint, uint16_t port)
{
    if (!s_netif) return;
    (void)wireguardif_update_endpoint(s_netif, (u8_t)peer, endpoint, port);
    (void)wireguardif_connect(s_netif, (u8_t)peer);
}

bool wireguard_tunnel_peer(size_t index, wireguard_tunnel_peer_t *state)
{
    if (!s_netif || index >= JETKVM_WIREGUARD_PEERS_MAX) return false;
    bool locked = wireguardif_lwip_lock();
    const struct wireguard_device *device = s_netif->state;
    const struct wireguard_peer *peer = &device->peers[index];
    const struct wireguard_keypair *session = &peer->curr_keypair;
    *state = (wireguard_tunnel_peer_t){
        .endpoint = ip4_addr_get_u32(ip_2_ip4(&peer->ip)),
        .port = peer->port,
        /* The answer to a handshake proves nothing until the peer uses it. */
        .has_session = session->valid && (session->initiator || session->last_rx),
        .session_age_ms = sys_now() - session->keypair_millis,
        .rx_bytes = peer->rx_bytes,
        .tx_bytes = peer->tx_bytes,
    };
    wireguardif_lwip_unlock(locked);
    return true;
}

uint16_t wireguard_tunnel_port(void)
{
    if (!s_netif) return 0;
    bool locked = wireguardif_lwip_lock();
    uint16_t port = ((struct wireguard_device *)s_netif->state)->udp_pcb->local_port;
    wireguardif_lwip_unlock(locked);
    return port;
}

bool wireguard_tunnel_address(uint8_t ipv4[4])
{
    uint32_t address = atomic_load(&s_address);
    memcpy(ipv4, &address, 4);
    return address != 0U;
}

bool wireguard_tunnel_address_taken(const jetkvm_wireguard_config_t *config)
{
    wireguard_prefix_t own;
    if (!wireguard_parse_prefix(config->address, &own)) return false;
    bool taken = false, locked = wireguardif_lwip_lock();
    const struct netif *netif;
    NETIF_FOREACH(netif)
        taken |= netif != s_netif && ip4_addr_get_u32(netif_ip4_addr(netif)) == lwip_htonl(own.address);
    wireguardif_lwip_unlock(locked);
    return taken;
}
