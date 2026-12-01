#!/usr/bin/env bash
# Run every host check: component suites, web-app packing, tool tests and IDF
# patch guards. Needs `idf.py reconfigure` first.
#
# The suites run side by side, JOBS at a time (default: the number of CPUs),
# the slowest first. Each one has its own TMPDIR, and its output is printed
# whole when it ends, so the log reads as if they ran one after another.
set -uo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo_root"
jobs="${JOBS:-$(nproc)}"

labels=()
commands=()
add() {
    labels+=("$1")
    commands+=("$2")
}

# The slowest suites start first, so that none of them starts last.
add "tools/combined_load unit tests" "node --test tools/combined_load/runner/combined_load.test.mjs"
for test in tools/tests/test_*.py; do
    add "python unittest $test" "python3 -m unittest discover -s tools/tests -t . -p $(basename "$test") -q"
done
for script in components/*/tests/run*host_test*.sh \
              components/*/tests/run_static_test.sh \
              components/*/tests/run_password_test.sh \
              components/*/tests/run_sctp_hid_test.sh \
              components/*/tests/*/run_host_test.sh; do
    [ -e "$script" ] || continue
    add "$script" "bash $script"
done
add "tools/web_app/run_host_tests.sh" "bash tools/web_app/run_host_tests.sh"
add "tools/integration stand-in TURN server" "node --test tools/integration/lib/turn.test.mjs"
add "patches/tests/run_static_test.sh" "bash patches/tests/run_static_test.sh"

slow_first=("tools/combined_load unit tests"
            "components/jetkvm_tailscale/tests/run_host_test.sh"
            "components/jetkvm_os_services/tests/run_host_tests.sh"
            "components/jetkvm_screen/tests/run_home_address_host_test.sh"
            "components/webrtc_transport/tests/run_host_tests.sh")
order=()
for label in "${slow_first[@]}"; do
    for i in "${!labels[@]}"; do
        [ "${labels[$i]}" = "$label" ] && order+=("$i")
    done
done
for i in "${!labels[@]}"; do
    [[ " ${order[*]} " == *" $i "* ]] || order+=("$i")
done

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

# Runs suite $1 in the background; its output goes to $work/$1.log and its
# exit status to $work/$1.status.
start() {
    local i="$1"
    mkdir -p "$work/tmp.$i"
    (
        export TMPDIR="$work/tmp.$i"
        bash -c "${commands[$i]}" > "$work/$i.log" 2>&1
        echo $? > "$work/$i.status"
    ) &
}

running=0
for i in "${order[@]}"; do
    if [ "$running" -ge "$jobs" ]; then
        wait -n
        running=$((running - 1))
    fi
    start "$i"
    running=$((running + 1))
done
wait

failed=0
for i in "${!labels[@]}"; do
    echo "== ${labels[$i]}"
    cat "$work/$i.log"
    if [ "$(cat "$work/$i.status" 2>/dev/null)" = 0 ]; then
        echo "-- ok: ${labels[$i]}"
    else
        echo "-- FAIL: ${labels[$i]}"
        failed=1
    fi
done

if [ "$failed" -ne 0 ]; then
    echo "== OVERALL: FAILURES"
    exit 1
fi
echo "== OVERALL: ALL TESTS PASS"
