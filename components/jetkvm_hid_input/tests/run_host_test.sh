#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
binary="$(mktemp)"
generated="$(mktemp -d)"
trap 'rm -f "$binary"; rm -r "$generated"' EXIT
python3 "$repo_root/tools/keyboard_layouts/generate.py" --output "$generated/keyboard_layouts_table.h"

cc -std=c11 -Wall -Wextra -Werror -pthread \
  -DJETKVM_HID_INPUT_PASTE_IDLE_TIMEOUT_MS=300U \
  -Wl,--wrap=malloc -Wl,--wrap=free \
  -I"$repo_root/components/jetkvm_hid_input/tests/compat" \
  -I"$repo_root/components/jetkvm_hid_input/tests" \
  -I"$repo_root/components/jetkvm_hid_input/include" \
  -I"$repo_root/components/control_protocol/include" -I"$generated" \
  -I"$repo_root/components/jetkvm_timing_log/include" \
  "$repo_root/components/jetkvm_hid_input/jetkvm_hid_input.c" \
  "$repo_root/components/control_protocol/keyboard_layouts.c" \
  "$repo_root/components/jetkvm_timing_log/jetkvm_timing_log.c" \
  "$repo_root/components/jetkvm_hid_input/tests/fake_runtime.c" \
  "$repo_root/components/jetkvm_hid_input/tests/test_jetkvm_hid_input.c" \
  -o "$binary"
"$binary"
