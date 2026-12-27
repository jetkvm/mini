#!/usr/bin/env bash
# Run every host check: component suites, web-app packing, tool tests and IDF
# patch guards.
#
#   tools/run_all_tests.sh [all|tools|firmware]
#
# "tools" runs the tests of tools/ that read neither the firmware's
# configuration nor managed_components; "firmware" runs the rest, which need
# `idf.py reconfigure` first. So CI runs "tools" while it configures.
#
# The suites run side by side, JOBS at a time (default: the number of CPUs),
# the slowest first. Each one has its own TMPDIR, and its output is printed
# whole when it ends, so the log reads as if they ran one after another.
# A suite that runs longer than SUITE_TIMEOUT seconds (default: 300) is
# stopped and fails.
set -uo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo_root"
jobs="${JOBS:-$(nproc)}"
suite_timeout="${SUITE_TIMEOUT:-300}"
group="${1:-all}"
case "$group" in
    all|tools|firmware) ;;
    *) echo "usage: $0 [all|tools|firmware]" >&2; exit 2 ;;
esac

labels=()
commands=()
add() {
    labels+=("$1")
    commands+=("$2")
}

# Tests that read managed_components, directly or through a component patch,
# need the configure step's download.
add_python_tests() {
    local test
    for test in tools/tests/test_*.py; do
        if grep -Eq 'managed_components|patches/.*\.patch' "$test"; then
            [ "$1" = firmware ] || continue
        else
            [ "$1" = tools ] || continue
        fi
        add "python unittest $test" "python3 -m unittest discover -s tools/tests -t . -p $(basename "$test") -q"
    done
}

if [ "$group" != firmware ]; then
    add "tools/combined_load unit tests" "node --test tools/combined_load/runner/combined_load.test.mjs"
    add_python_tests tools
    add "tools/integration stand-in TURN server" "node --test tools/integration/lib/turn.test.mjs"
    add "tools/integration input device types" "node --test tools/integration/lib/input_devices.test.mjs"
    add "tools/integration settings restore" "node --test tools/integration/lib/mini.test.mjs"
fi
if [ "$group" != tools ]; then
    add_python_tests firmware
    for script in components/*/tests/run*host_test*.sh \
                  components/*/tests/run_static_test.sh \
                  components/*/tests/run_password_test.sh \
                  components/*/tests/run_sctp_hid_test.sh \
                  components/*/tests/*/run_host_test.sh; do
        [ -e "$script" ] || continue
        add "$script" "bash $script"
    done
    add "tools/web_app/run_host_tests.sh" "bash tools/web_app/run_host_tests.sh"
    add "patches/tests/run_static_test.sh" "bash patches/tests/run_static_test.sh"
fi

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
        begun=$SECONDS
        timeout --kill-after=10 "$suite_timeout" bash -c "${commands[$i]}" > "$work/$i.log" 2>&1
        echo $? > "$work/$i.status"
        echo $((SECONDS - begun)) > "$work/$i.seconds"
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
    took="$(cat "$work/$i.seconds" 2>/dev/null) s"
    status="$(cat "$work/$i.status" 2>/dev/null)"
    if [ "$status" = 0 ]; then
        echo "-- ok: ${labels[$i]} ($took)"
    elif [ "$status" = 124 ]; then
        echo "-- FAIL: ${labels[$i]} (timed out after ${suite_timeout} s)"
        failed=1
    else
        echo "-- FAIL: ${labels[$i]} ($took)"
        failed=1
    fi
done

if [ "$failed" -ne 0 ]; then
    echo "== OVERALL: FAILURES"
    exit 1
fi
echo "== OVERALL: ALL TESTS PASS"
