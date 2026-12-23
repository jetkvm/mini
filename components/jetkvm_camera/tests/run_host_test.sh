#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

cc -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined \
  -I"$repo_root/components/jetkvm_camera/tests/compat" \
  -I"$repo_root/components/jetkvm_camera/include" \
  "$repo_root/components/jetkvm_camera/jetkvm_camera_jpeg.c" \
  "$repo_root/components/jetkvm_camera/tests/test_jetkvm_camera_jpeg.c" \
  -o "$work/test"
"$work/test" "$work"

cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
  -I"$repo_root/components/jetkvm_camera/tests/lifecycle" \
  -I"$repo_root/components/jetkvm_camera/tests/compat" \
  -I"$repo_root/components/jetkvm_camera/include" \
  "$repo_root/components/jetkvm_camera/jetkvm_camera_jpeg.c" \
  "$repo_root/components/jetkvm_camera/tests/lifecycle/test_camera_frame_memory.c" \
  -o "$work/frame_memory"
"$work/frame_memory"

if ! command -v ffmpeg > /dev/null; then
  echo "jetkvm_camera black frame decode: SKIP (no ffmpeg)"
  exit 0
fi
for jpeg in "$work"/black-*.jpg; do
  size="${jpeg##*/black-}"
  size="${size%.jpg}"
  ffmpeg -v error -i "$jpeg" -f rawvideo -pix_fmt gray -y "$work/frame.gray"
  python3 - "$work/frame.gray" "${size%x*}" "${size#*x}" <<'EOF'
import sys
samples = open(sys.argv[1], "rb").read()
width, height = int(sys.argv[2]), int(sys.argv[3])
assert len(samples) == width * height, (len(samples), width, height)
assert not any(samples), f"{width}x{height}: a luminance sample is not 0"
EOF
done
echo "jetkvm_camera black frame decode: PASS"
