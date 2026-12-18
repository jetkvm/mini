#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
binary="$(mktemp)"
trap 'rm -f "$binary"' EXIT

cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I"$repo_root/components/jetkvm_api/include" \
  -I"$repo_root/managed_components/espressif__cjson/cJSON" \
  "$repo_root/components/jetkvm_api/api_core.c" \
  "$repo_root/components/jetkvm_api/api_actions.c" \
  "$repo_root/managed_components/espressif__cjson/cJSON/cJSON.c" \
  "$repo_root/components/jetkvm_api/tests/test_api_core.c" \
  -o "$binary"
"$binary"
python3 "$repo_root/components/jetkvm_api/tests/test_api_reference.py"
