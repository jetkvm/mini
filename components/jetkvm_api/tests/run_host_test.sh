#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
generated="$(mktemp -d)"
binary="$generated/test_api_core"
trap 'rm -rf "$generated"' EXIT

python3 "$repo_root/tools/keyboard_layouts/generate.py" --output "$generated/keyboard_layouts_table.h"

cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I"$repo_root/components/jetkvm_api/include" \
  -I"$repo_root/components/control_protocol/include" -I"$generated" \
  "$repo_root/components/jetkvm_api/api_core.c" \
  "$repo_root/components/control_protocol/keyboard_layouts.c" \
  "$repo_root/components/jetkvm_api/tests/test_api_core.c" \
  -o "$binary"
"$binary"
python3 "$repo_root/components/jetkvm_api/tests/test_api_reference.py"
