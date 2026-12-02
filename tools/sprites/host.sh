#!/bin/sh
# Runs on the rig host (GNOME), beside sprites.html. sprites.mjs copies and calls it.
#   host.sh mode [<width> <height> <hz>]   print "<width> <height> <hz>", then set a mode
#   host.sh show <sprites> <hz>            show the page full screen
#   host.sh count                          the page's "n= frames= late= size=" line
#   host.sh close
set -e
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
export DBUS_SESSION_BUS_ADDRESS="${DBUS_SESSION_BUS_ADDRESS:-unix:path=$XDG_RUNTIME_DIR/bus}"
eval "$(systemctl --user show-environment | grep -E '^(WAYLAND_DISPLAY|DISPLAY|XAUTHORITY|XDG_SESSION_TYPE)=' | sed 's/^/export /')"
dir=$(cd "$(dirname "$0")" && pwd)
unit=jetkvm-sprites
close() { systemctl --user stop $unit 2>/dev/null || true; systemctl --user reset-failed $unit 2>/dev/null || true; }
case "$1" in
mode)
  shift
  python3 - "$@" <<'EOF'
import sys
from gi.repository import Gio, GLib
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
call = lambda method, arguments: bus.call_sync(
    "org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
    "org.gnome.Mutter.DisplayConfig", method, arguments, None, Gio.DBusCallFlags.NONE, -1, None)
serial, monitors, logicals, _ = call("GetCurrentState", None).unpack()
x, y, scale, transform, primary, assigned, _l = logicals[0]
connector = assigned[0][0]
modes = next(m for m in monitors if m[0][0] == connector)[1]
current = next(m for m in modes if m[6].get("is-current"))
print(current[1], current[2], round(current[3]))
if len(sys.argv) > 3:
    in_use = [(c[0], logical[2]) for logical in logicals for c in logical[5]]
    if len(in_use) != 1 or in_use[0][1] != 1.0:
        sys.exit("a mode change needs one display in use, at a scale of 100 %; this host has " +
                 ", ".join("%s at %d %%" % (name, round(scale * 100)) for name, scale in in_use))
    wanted, rate = (int(sys.argv[1]), int(sys.argv[2])), float(sys.argv[3])
    fit = sorted((m for m in modes if (m[1], m[2]) == wanted), key=lambda m: abs(m[3] - rate))
    if not fit:
        sys.exit("%s offers no %dx%d" % ((connector,) + wanted))
    if not fit[0][6].get("is-current"):
        call("ApplyMonitorsConfig", GLib.Variant("(uua(iiduba(ssa{sv}))a{sv})",
             (serial, 1, [(x, y, scale, transform, primary, [(connector, fit[0][0], {})])], {})))
EOF
  ;;
show)
  close
  rm -rf "$dir/profile"
  gdbus call --session --dest org.gnome.ScreenSaver --object-path /org/gnome/ScreenSaver \
    --method org.gnome.ScreenSaver.SetActive false >/dev/null 2>&1 || true
  systemd-run --user --quiet --collect --unit=$unit \
    gnome-session-inhibit --inhibit idle --reason "JetKVM sprites" \
    "$(command -v google-chrome || command -v chromium)" --kiosk "file://$dir/sprites.html?n=$2&hz=$3" \
    --remote-debugging-port=9222 --no-first-run --no-default-browser-check --password-store=basic \
    --disable-features=Translate --test-type --user-data-dir="$dir/profile" ;;
count) curl -s http://127.0.0.1:9222/json | grep -o 'n=[0-9]* frames=[0-9]* late=[0-9]* size=[0-9x]*' | head -1 ;;
close) close ;;
esac
