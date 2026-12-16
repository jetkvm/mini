#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "crypto/refc/x25519.h"
#include "lwip/dns.h"
#include "lwip/inet_chksum.h"
#include "lwip/init.h"
#include "lwip/ip.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/tcp.h"
#include "lwip/prot/udp.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "wireguard_config.h"
#include "wireguard_tunnel.h"
#include "wireguardif.h"

enum { SERVERS = 2, ECHO_PORT = 5000, HOST_PORT = 40000, DATAGRAMS = 32 };

static uint32_t clock_ms = 1000;
uint32_t sys_now(void) { return clock_ms; }
uint32_t wireguard_sys_now(void) { return clock_ms; }
void wireguard_random_bytes(void *data, size_t length)
{
    for (size_t i = 0; i < length; ++i) ((uint8_t *)data)[i] = (uint8_t)rand();
}
void wireguard_tai64n_now(uint8_t *data)
{
    memset(data, 0, 12);
    for (unsigned i = 0; i < 4; ++i) data[4 + i] = (uint8_t)(clock_ms >> (24 - 8 * i));
}
bool wireguard_is_under_load(void) { return false; }

typedef struct {
    uint8_t bytes[1600];
    size_t length;
    uint16_t port;
    int server; /* -1 for one to the device. */
    const char *source;
} datagram_t;
static datagram_t wire[DATAGRAMS];
static size_t wire_used;

static struct {
    const char *endpoint;
    struct netif netif;
    char private_key[JETKVM_WIREGUARD_KEY_CAPACITY], public_key[JETKVM_WIREGUARD_KEY_CAPACITY];
    uint16_t device_port;
    uint64_t data_bytes_in, data_bytes_out;
    unsigned packets;
    uint8_t last[1600];
} servers[SERVERS] = {{.endpoint = "192.168.50.1"}, {.endpoint = "198.51.100.7"}};

static struct netif lan;
static unsigned plain_on_lan;
static uint32_t last_plain_destination;

static uint32_t address(const char *text)
{
    ip4_addr_t parsed;
    assert(ip4addr_aton(text, &parsed));
    return ip4_addr_get_u32(&parsed);
}

static void on_wire(int server, const void *bytes, size_t length, uint16_t port, const char *source)
{
    assert(wire_used < DATAGRAMS && length <= sizeof(wire[0].bytes));
    datagram_t *datagram = &wire[wire_used++];
    memcpy(datagram->bytes, bytes, length);
    datagram->length = length;
    datagram->port = port;
    datagram->server = server;
    datagram->source = source;
}

static err_t lan_output(struct netif *netif, struct pbuf *packet, const ip4_addr_t *next_hop)
{
    (void)netif; (void)next_hop;
    uint8_t bytes[1600];
    size_t length = pbuf_copy_partial(packet, bytes, sizeof(bytes), 0);
    const struct ip_hdr *ip = (const void *)bytes;
    const struct udp_hdr *udp = (const void *)(bytes + IP_HLEN);
    for (int i = 0; i < SERVERS; ++i) {
        if (ip->dest.addr != address(servers[i].endpoint) ||
            lwip_ntohs(udp->dest) != 51820) continue;
        on_wire(i, bytes + IP_HLEN + UDP_HLEN, length - IP_HLEN - UDP_HLEN, lwip_ntohs(udp->src), NULL);
        return ERR_OK;
    }
    ++plain_on_lan;
    last_plain_destination = ip->dest.addr;
    return ERR_OK;
}

static err_t server_output(uint32_t destination, uint16_t port, const uint8_t *bytes, size_t length,
                           void *ctx)
{
    size_t index = (size_t)(uintptr_t)ctx;
    assert(destination == address("192.168.1.10"));
    if (bytes[0] == MESSAGE_TRANSPORT_DATA) servers[index].data_bytes_out += length;
    on_wire(-1, bytes, length, port, servers[index].endpoint);
    return ERR_OK;
}

static err_t server_input(struct pbuf *packet, struct netif *netif)
{
    for (size_t i = 0; i < SERVERS; ++i) {
        if (netif != &servers[i].netif) continue;
        ++servers[i].packets;
        pbuf_copy_partial(packet, servers[i].last, sizeof(servers[i].last), 0);
    }
    pbuf_free(packet);
    return ERR_OK;
}

static struct pbuf *udp_packet(const char *source, uint16_t source_port, const char *destination,
                               uint16_t port, const void *data, size_t length)
{
    struct pbuf *packet = pbuf_alloc(PBUF_IP, (u16_t)(IP_HLEN + UDP_HLEN + length), PBUF_RAM);
    assert(packet);
    memset(packet->payload, 0, IP_HLEN + UDP_HLEN);
    struct ip_hdr *ip = packet->payload;
    struct udp_hdr *udp = (void *)((uint8_t *)packet->payload + IP_HLEN);
    IPH_VHL_SET(ip, 4, IP_HLEN / 4);
    IPH_LEN_SET(ip, lwip_htons(packet->tot_len));
    IPH_TTL_SET(ip, 64);
    IPH_PROTO_SET(ip, IP_PROTO_UDP);
    ip->src.addr = address(source);
    ip->dest.addr = address(destination);
    IPH_CHKSUM_SET(ip, inet_chksum(ip, IP_HLEN));
    udp->src = lwip_htons(source_port);
    udp->dest = lwip_htons(port);
    udp->len = lwip_htons((u16_t)(UDP_HLEN + length));
    memcpy((uint8_t *)packet->payload + IP_HLEN + UDP_HLEN, data, length);
    return packet;
}

static void deliver(void)
{
    while (wire_used) {
        datagram_t datagram = wire[0];
        memmove(wire, wire + 1, --wire_used * sizeof(wire[0]));
        if (datagram.server < 0) {
            assert(ip_input(udp_packet(datagram.source, 51820, "192.168.1.10", datagram.port,
                                       datagram.bytes, datagram.length), &lan) == ERR_OK);
            continue;
        }
        if (datagram.bytes[0] == MESSAGE_TRANSPORT_DATA)
            servers[datagram.server].data_bytes_in += datagram.length;
        servers[datagram.server].device_port = datagram.port;
        assert(wireguardif_inject_packet(&servers[datagram.server].netif, address("192.168.1.10"),
                                         datagram.port, datagram.bytes, datagram.length) == ERR_OK);
    }
}

static void on_datagram(void *arg, struct udp_pcb *socket, struct pbuf *packet,
                        const ip_addr_t *from, u16_t port)
{
    (void)arg; (void)socket;
    ip_addr_t source = *from;
    wireguard_tunnel_receive(packet, &source, port);
}

static unsigned echoed;
static void echo(void *arg, struct udp_pcb *socket, struct pbuf *packet, const ip_addr_t *from,
                 u16_t port)
{
    (void)arg;
    ++echoed;
    assert(udp_sendto(socket, packet, from, port) == ERR_OK);
    pbuf_free(packet);
}

static void make_keys(char *private_key, char *public_key)
{
    uint8_t scalar[32], point[32];
    size_t length = JETKVM_WIREGUARD_KEY_CAPACITY;
    wireguard_random_bytes(scalar, sizeof(scalar));
    assert(wireguard_base64_encode(scalar, sizeof(scalar), private_key, &length));
    length = JETKVM_WIREGUARD_KEY_CAPACITY;
    (void)x25519_base(point, scalar, 1);
    assert(wireguard_base64_encode(point, sizeof(point), public_key, &length));
}

static void start_server(size_t index, const char *device_key, const uint8_t *preshared_key)
{
    struct wireguardif_init_data init = {.private_key = servers[index].private_key};
    struct netif *netif = &servers[index].netif;
    *netif = (struct netif){.state = &init, .input = server_input};
    wireguardif_disable_socket_bind();
    assert(wireguardif_init(netif) == ERR_OK);
    wireguardif_set_udp_output(netif, server_output, (void *)(uintptr_t)index);
    struct wireguardif_peer peer;
    u8_t added;
    wireguardif_peer_init(&peer);
    peer.public_key = device_key;
    peer.preshared_key = preshared_key;
    peer.keep_alive = 0;
    IP_ADDR4(&peer.allowed_ip, 10, 8, 0, 5);
    IP_ADDR4(&peer.allowed_mask, 255, 255, 255, 255);
    assert(wireguardif_add_peer(netif, &peer, &added) == ERR_OK);
}

static void host_sends(size_t server, const char *source, const char *destination)
{
    struct netif *netif = &servers[server].netif;
    struct pbuf *packet = udp_packet(source, HOST_PORT, destination, ECHO_PORT, "ping", 4);
    ip4_addr_t device = {.addr = address("10.8.0.5")};
    assert(netif->output(netif, packet, &device) == ERR_OK);
    pbuf_free(packet);
    deliver();
}

static bool answered_on_lan(const char *destination)
{
    unsigned received = echoed;
    struct pbuf *packet = udp_packet("192.168.1.20", HOST_PORT, destination, ECHO_PORT, "ping", 4);
    if (lan.input(packet, &lan) != ERR_OK) pbuf_free(packet);
    deliver();
    return echoed == received + 1 && last_plain_destination == address("192.168.1.20");
}

static bool answered_through(size_t server, const char *host)
{
    unsigned before = servers[server].packets, plain = plain_on_lan, received = echoed;
    host_sends(server, host, "10.8.0.5");
    const struct ip_hdr *ip = (const void *)servers[server].last;
    return echoed == received + 1 && plain_on_lan == plain &&
        servers[server].packets == before + 1 && ip->dest.addr == address(host) &&
        ip->src.addr == address("10.8.0.5") &&
        !memcmp(servers[server].last + IP_HLEN + UDP_HLEN, "ping", 4);
}

static bool device_sends_to_lan(struct udp_pcb *socket, const char *destination)
{
    unsigned plain = plain_on_lan;
    ip_addr_t to = IPADDR4_INIT(address(destination));
    struct pbuf *packet = pbuf_alloc(PBUF_TRANSPORT, 4, PBUF_RAM);
    assert(packet);
    memset(packet->payload, 0, 4);
    (void)udp_sendto(socket, packet, &to, HOST_PORT);
    pbuf_free(packet);
    deliver();
    return plain_on_lan == plain + 1 && last_plain_destination == address(destination);
}

static err_t lan_ready(struct netif *netif)
{
    netif->name[0] = 'e';
    netif->name[1] = 'n';
    netif->output = lan_output;
    netif->mtu = 1500;
    return ERR_OK;
}

static void connect(size_t peer)
{
    ip_addr_t endpoint = IPADDR4_INIT(address(servers[peer].endpoint));
    wireguard_tunnel_connect(peer, &endpoint, 51820);
    wireguard_tunnel_periodic();
    deliver();
}

static bool has_session(size_t peer)
{
    wireguard_tunnel_peer_t state;
    assert(wireguard_tunnel_peer(peer, &state));
    return state.has_session;
}

int main(void)
{
    static jetkvm_wireguard_config_t config;
    char device_key[JETKVM_WIREGUARD_KEY_CAPACITY], error[JETKVM_WIREGUARD_ERROR_CAPACITY];
    char text[1024];
    uint8_t preshared[32], own[4];
    bool ipv6_left_out;
    srand(1);
    lwip_init();
    ip4_addr_t ip = {address("192.168.1.10")}, mask = {address("255.255.255.0")},
               gateway = {address("192.168.1.1")};
    assert(netif_add(&lan, &ip, &mask, &gateway, NULL, lan_ready, ip_input));
    netif_set_default(&lan);
    netif_set_up(&lan);
    netif_set_link_up(&lan);
    struct udp_pcb *socket = udp_new();
    assert(socket && udp_bind(socket, IP4_ADDR_ANY, ECHO_PORT) == ERR_OK);
    udp_recv(socket, echo, NULL);

    char private_key[JETKVM_WIREGUARD_KEY_CAPACITY], preshared_text[JETKVM_WIREGUARD_KEY_CAPACITY];
    size_t length = sizeof(preshared_text);
    make_keys(private_key, device_key);
    wireguard_random_bytes(preshared, sizeof(preshared));
    assert(wireguard_base64_encode(preshared, sizeof(preshared), preshared_text, &length));
    for (size_t i = 0; i < SERVERS; ++i) make_keys(servers[i].private_key, servers[i].public_key);
    start_server(0, device_key, preshared);
    start_server(1, device_key, NULL);

    snprintf(text, sizeof(text),
             "[Interface]\nPrivateKey = %s\nAddress = 10.8.0.5/24\nMTU = 1380\n"
             "[Peer]\nPublicKey = %s\nPresharedKey = %s\nEndpoint = %s\n"
             "AllowedIPs = 10.8.0.0/24, 172.20.0.0/16, 8.8.8.0/24, 192.168.50.0/24\n"
             "[Peer]\nPublicKey = %s\nEndpoint = %s\nAllowedIPs = 10.8.0.9/32\n",
             private_key, servers[0].public_key, preshared_text, servers[0].endpoint,
             servers[1].public_key, servers[1].endpoint);
    assert(wireguard_config_parse(text, &config, &ipv6_left_out, error));
    config.enabled = true;
    assert(wireguard_config_validate(&config, error));

    assert(!wireguard_tunnel_address(own));
    jetkvm_wireguard_config_t same = config;
    strcpy(same.address, "192.168.1.10/24");
    assert(wireguard_tunnel_address_taken(&same) && !wireguard_tunnel_address_taken(&config));
    assert(wireguard_tunnel_start(&config, on_datagram));
    assert(!wireguard_tunnel_address_taken(&config));
    assert(wireguard_tunnel_address(own) && !memcmp(own, (uint8_t[]){10, 8, 0, 5}, 4));
    assert(!has_session(0) && !has_session(1));
    /* The web server trusts a connection to the address in the VPN, so the
     * local network must not reach it, with or without a session. */
    assert(answered_on_lan("192.168.1.10") && !answered_on_lan("10.8.0.5"));
    connect(0);
    connect(1);
    assert(has_session(0) && has_session(1));

    assert(answered_through(0, "10.8.0.2"));
    assert(answered_through(0, "172.20.1.7"));
    /* A VPN host with the address of the device's DNS server. */
    ip_addr_t resolver = IPADDR4_INIT(address("172.20.0.53"));
    dns_setserver(0, &resolver);
    host_sends(0, "172.20.0.53", "10.8.0.5");
    assert(device_sends_to_lan(socket, "172.20.0.53"));
    assert(answered_through(1, "10.8.0.9"));
    assert(answered_through(0, "10.8.0.2"));

    assert(answered_on_lan("192.168.1.10") && !answered_on_lan("10.8.0.5"));

    assert(device_sends_to_lan(socket, "10.8.0.77"));
    assert(device_sends_to_lan(socket, "1.1.1.1"));
    host_sends(0, "8.8.8.8", "10.8.0.5");
    assert(device_sends_to_lan(socket, "8.8.8.8"));
    /* The server's own address, which its tunnel packets can carry, must not
     * lead the tunnel into itself. */
    host_sends(0, servers[0].endpoint, "10.8.0.5");
    assert(answered_through(0, "10.8.0.2"));

    unsigned received = echoed;
    host_sends(0, "10.8.0.2", "192.168.1.10");
    host_sends(0, "10.8.0.2", "10.8.0.255");
    host_sends(0, "192.168.77.1", "10.8.0.5");
    host_sends(1, "10.8.0.2", "10.8.0.5");
    assert(echoed == received);

    wireguard_tunnel_peer_t state;
    assert(wireguard_tunnel_peer(0, &state));
    assert(state.endpoint == address(servers[0].endpoint) && state.port == 51820);
    assert(state.tx_bytes == servers[0].data_bytes_in && state.rx_bytes == servers[0].data_bytes_out);
    assert(state.rx_bytes > 0 && servers[0].device_port == wireguard_tunnel_port());

    assert(!device_sends_to_lan(socket, "10.8.0.2"));
    clock_ms += 181000;
    assert(device_sends_to_lan(socket, "10.8.0.2"));

    connect(0);
    assert(answered_through(0, "10.8.0.2"));
    ip_addr_t device_address = IPADDR4_INIT(address("10.8.0.5")), host = IPADDR4_INIT(address("10.8.0.2"));
    struct tcp_pcb *call = tcp_new();
    assert(call && tcp_bind(call, &device_address, 0) == ERR_OK &&
           tcp_connect(call, &host, 80, NULL) == ERR_OK);
    deliver();
    unsigned before_stop = servers[0].packets;
    wireguard_tunnel_stop();
    deliver();
    const struct tcp_hdr *reset = (const void *)(servers[0].last + IP_HLEN);
    assert(servers[0].packets == before_stop + 1 && (TCPH_FLAGS(reset) & TCP_RST));
    wireguard_tunnel_stop();
    assert(!wireguard_tunnel_address(own) && !wireguard_tunnel_peer(0, &state));
    assert(device_sends_to_lan(socket, "10.8.0.2"));
    config.listen_port = 41000;
    assert(wireguard_tunnel_start(&config, on_datagram) && wireguard_tunnel_port() == 41000);
    assert(device_sends_to_lan(socket, "10.8.0.2"));
    clock_ms += 1000;
    connect(0);
    assert(servers[0].device_port == 41000 && answered_through(0, "10.8.0.2"));
    wireguard_tunnel_stop();
    config.listen_port = ECHO_PORT;
    assert(!wireguard_tunnel_start(&config, on_datagram) && !wireguard_tunnel_address(own));

    for (size_t i = 0; i < SERVERS; ++i) wireguardif_shutdown(&servers[i].netif);
    udp_remove(socket);
    puts("WireGuard tunnel: handshakes, answers, routes, input rules and restart: PASS");
    return 0;
}
