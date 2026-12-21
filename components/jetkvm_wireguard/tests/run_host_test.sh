#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../../.." && pwd)"
lwip="${IDF_PATH:-/nonexistent}/components/lwip"
if [ ! -d "$lwip/lwip/src/core" ]; then
    echo "SKIP WireGuard host tests: need IDF_PATH"
    exit 0
fi
generated="$(mktemp -d)"
trap 'rm -r "$generated"' EXIT
tests="$root/components/jetkvm_wireguard/tests"
tailscale_tests="$root/components/jetkvm_tailscale/tests"
wg="$root/third_party/microlink/components/wireguard_lwip/src"
cjson="$root/managed_components/espressif__cjson/cJSON"
library=("$wg/crypto.c" "$wg"/crypto/refc/{blake2s,chacha20,chacha20poly1305,poly1305-donna,x25519}.c)
flags=(-std=gnu11 -g -fsanitize=address,undefined -DWIREGUARD_CRYPTO_REFC=1
  -I"$wg" -I"$wg/crypto/refc" -I"$root/components/jetkvm_wireguard"
  -I"$root/components/jetkvm_wireguard/include" -I"$root/components/control_protocol/include"
  -I"$root/components/jetkvm_virtual_media/include")

{
    echo '#include "lwip/ip4.h"'
    echo 'struct netif *'
    sed -n '/^ip4_route_src_hook/,/^}/p' "$lwip/port/hooks/lwip_default_hooks.c"
} > "$generated/route_hook.c"
cc "${flags[@]}" -Dtcpip_input=ip_input \
  -I"$tests/lwip_host" -I"$tailscale_tests/lwip_host" -I"$lwip/lwip/src/include" \
  "$tests/test_wireguard_tunnel.c" "$tests/../wireguard_tunnel.c" "$tests/../wireguard_config.c" \
  "$root/components/jetkvm_tailscale/tunnel_input.c" "$generated/route_hook.c" "$wg/wireguard.c" "$wg/wireguardif.c" "${library[@]}" \
  "$lwip"/lwip/src/core/*.c "$lwip"/lwip/src/core/ipv4/*.c "$lwip"/lwip/src/core/ipv6/*.c \
  -lm -Wl,--wrap=ip4_route_src_hook -Wl,--wrap=ip4_input -o "$generated/tunnel"
"$generated/tunnel"

python3 "$root/tools/keyboard_layouts/generate.py" --output "$generated/keyboard_layouts_table.h"
cc "${flags[@]}" -Wall -Wextra -Werror -Wno-sign-compare -Wno-unused-parameter -Wno-stringop-overread \
  -I"$tests/worker_host" -I"$tailscale_tests/settings_host" -I"$tailscale_tests/lwip_host" \
  -I"$lwip/lwip/src/include" -I"$generated" -I"$cjson" \
  "$tests/test_wireguard_settings.c" "$tests/../wireguard.c" "$tests/../wireguard_config.c" \
  "$root"/components/control_protocol/*.c "$wg/wireguard.c" "${library[@]}" \
  "$lwip/lwip/src/core/ipv4/ip4_addr.c" "$lwip/lwip/src/core/def.c" \
  "$cjson/cJSON.c" -lm -o "$generated/settings"
"$generated/settings"
"$generated/settings" unusable
