#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../../.." && pwd)"
cjson="$root/managed_components/espressif__cjson/cJSON"
generated="$(mktemp -d)"
trap 'rm -r "$generated"' EXIT
python3 "$root/tools/keyboard_layouts/generate.py" --output "$generated/keyboard_layouts_table.h"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$root/components/jetkvm_network_settings/tests/compat" \
  -I"$root/components/jetkvm_network_settings/include" \
  -I"$root/components/control_protocol/include" -I"$generated" \
  -I"$root/components/jetkvm_virtual_media/include" -I"$cjson" \
  "$root"/components/control_protocol/*.c \
  "$root/components/jetkvm_network_settings/network_settings_core.c" \
  "$root/components/jetkvm_network_settings/tests/test_network.c" \
  "$cjson/cJSON.c" -lm -o /tmp/kvm-mini-network-test
/tmp/kvm-mini-network-test
