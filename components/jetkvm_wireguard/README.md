# WireGuard

This component connects the Mini to a WireGuard VPN, so that a browser in the VPN reaches the Mini's web interface at the Mini's address in the VPN. The attached computer gets no access to the VPN, and the Mini forwards no packets.

## Interface

- `getWireguardSettings`, `setWireguardSettings`, `getWireguardStatus` and `parseWireguardConfig` use the settings and status fields of upstream JetKVM. `parseWireguardConfig` reads a wg-quick config file and stores nothing; `ipv6_left_out` in its result is a Mini addition.
- Stored keys never appear in RPC results. `getWireguardSettings` gives a mask in place of the private and preshared keys, and a mask in `setWireguardSettings` keeps the stored key. `parseWireguardConfig` returns the keys of the text it was given, which the page then saves.
- The settings are in NVS (`jk_wireguard/config_v1`).

## Constraints

- IPv4 only, with one address. `parseWireguardConfig` leaves the IPv6 parts of a file out.
- Tailscale and WireGuard are never on at the same time. Each refuses to turn on while the other is on.
- The address has a /32 netmask and the tunnel is never the default route, so a config with `AllowedIPs = 0.0.0.0/0` does not take the Mini's own traffic to the cloud, the update server or the local network.
- A packet for the tunnel's address is taken only when it arrived on the tunnel (`tunnel_input.c` of `jetkvm_tailscale`). Local network access off depends on this rule: it admits a connection by its local address. The tunnel therefore stays down while its address is also the Mini's address in its local network, and turning on such a config is refused.
- TCP replies leave through the tunnel because their source is the tunnel's address. WebRTC sends from a socket without an address, so the tunnel keeps the last 16 hosts that sent it packets, for 180 s each, and a wrap of ESP-IDF's `ip4_route_src_hook` routes UDP to them through the tunnel. It keeps only private and CGNAT addresses and those of the Mini's VPN network, so that a peer with wide allowed IPs cannot draw the Mini's traffic to a public server into the tunnel. A browser with a public address in the VPN therefore gets the page but no video. The Mini's DNS servers keep the route of its network.
- `DNS` in a config file is ignored. The Mini resolves the server's name with the DNS servers of its network, and again when the server does not answer.
- One task owns the tunnel and its cryptography. Its stack is in PSRAM, so it must not write NVS. `setWireguardSettings` writes the settings on the task of the RPC.
- The WireGuard code is `third_party/microlink/components/wireguard_lwip`, which the Tailscale client also uses.

Host tests run with `tests/run_host_test.sh` and need `IDF_PATH`. `tools/integration` and `tools/combined_load` test the tunnel on a Mini against a WireGuard server that they start themselves (`tools/wireguard_peer`).
