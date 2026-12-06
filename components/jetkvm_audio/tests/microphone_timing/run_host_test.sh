#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

cc -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined \
  -fno-sanitize-recover=all \
  -I"$repo_root/components/jetkvm_audio" \
  "$repo_root/components/jetkvm_audio/microphone_timing.c" \
  "$repo_root/components/jetkvm_audio/tests/microphone_timing/test_microphone_timing.c" \
  -o "$work/test"
"$work/test"
