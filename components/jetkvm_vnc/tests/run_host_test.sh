#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../../.." && pwd)"
vnc="$root/components/jetkvm_vnc"
control="$root/components/control_protocol"
out="$(mktemp -d)"
trap 'rm -r "$out"' EXIT
python3 "$root/tools/keyboard_layouts/generate.py" --output "$out/keyboard_layouts_table.h"
flags=(-std=gnu17 -O1 -g -Wall -Wextra -Werror -Wno-unused-result -fsanitize=address,undefined -pthread
  -include "$vnc/tests/host/fake_idf.h" -I"$vnc/tests/host" -I"$vnc" -I"$vnc/include" -I"$out"
  -I"$control/include" -I"$control" -I"$root/components/webrtc_transport/include")
formats=("$vnc"/rfb_*.c "$control/keyboard_layouts.c")
cc "${flags[@]}" "$vnc/tests/test_rfb.c" "${formats[@]}" -o "$out/rfb"
"$out/rfb"
cc "${flags[@]}" "-DVNC_PORT=vnc_test_port" "$vnc/tests/test_vnc_server.c" "$vnc"/vnc_*.c "${formats[@]}" -o "$out/server"
"$out/server"
