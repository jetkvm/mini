#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
binary="$(mktemp)"
trap 'rm -f "$binary"' EXIT

cc -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined \
  -I"$repo_root/components/jetkvm_memory_owners" \
  "$repo_root/components/jetkvm_memory_owners/memory_owners_table.c" \
  "$repo_root/components/jetkvm_memory_owners/tests/test_memory_owners_table.c" \
  -o "$binary"
"$binary"
