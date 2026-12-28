#!/usr/bin/env bash
set -euo pipefail

component="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
binary="$(mktemp)"
trap 'rm -f "$binary"' EXIT

cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I"$component/tests/compat" -I"$component/include" \
  "$component/jetkvm_ethernet_stats.c" "$component/jetkvm_ethernet_selftest.c" "$component/jetkvm_ethernet_probe.c" \
  "$component/tests/test_jetkvm_ethernet_stats.c" \
  -lm -o "$binary"
"$binary"
