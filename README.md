<div align="center">

![JetKVM Mini](docs/assets/banner.png)

Firmware for the JetKVM Mini, a KVM-over-IP device built on the ESP32-P4.

[![Tests](https://img.shields.io/github/actions/workflow/status/jetkvm/mini/tests.yml?branch=main&style=flat-square&label=tests)](https://github.com/jetkvm/mini/actions/workflows/tests.yml)
[![License](https://img.shields.io/github/license/jetkvm/mini?style=flat-square)](LICENSE)

[Website](https://jetkvm.com) &bull;
[Docs](https://jetkvm.com/docs/devices/jetkvm-mini) &bull;
[Hardware](#hardware) &bull;
[Build](#build-and-flash) &bull;
[Testing](docs/testing.md) &bull;
[Security](SECURITY.md)

</div>

---

Plug the Mini into a computer's HDMI and USB ports, and control that computer from a browser: see its screen, type, click and boot it from a disk image, from anywhere on your network or through JetKVM Cloud.

## Features

- **Video and sound**: HDMI capture up to 1080p30 or 720p60 and the computer's audio, streamed to the browser over WebRTC.
- **Keyboard and mouse**: the Mini is a USB keyboard and mouse to the computer, so it works in the BIOS and before any OS starts.
- **Virtual media**: mount a disk or CD-ROM image from the TF card or from a URL, and boot the computer from it.
- **The JetKVM web UI**: the same UI as [JetKVM](https://github.com/jetkvm/kvm), served from the device.
- **Remote access**: JetKVM Cloud, Tailscale and WireGuard, plus MQTT for home automation.
- **Hotspot mode** (Mini W): where there is no network to join, the Mini W hosts its own Wi-Fi network.
- **Local discovery**: the Mini answers to `<hostname>.local` and advertises itself as `_jetkvm._tcp` (Bonjour/DNS-SD), with TXT records for its device ID, setup state and firmware version.
- **OS Services**: with the OS Services companion installed on the computer, the Mini can show its desktop at higher resolutions and share a terminal, the clipboard and file drops.
- **Signed updates**: firmware updates over the air, verified against a GPG signature.

## Hardware

<table>
<tr>
<td align="center"><img src="docs/assets/jetkvm-mini-back.webp" alt="Back of the JetKVM Mini: Ethernet, HDMI and two USB-C ports" width="400"><br><b>JetKVM Mini</b>: wired, IP101 Ethernet</td>
<td align="center"><img src="docs/assets/jetkvm-mini-w-back.webp" alt="Back of the JetKVM Mini W: two USB-C ports and HDMI" width="400"><br><b>JetKVM Mini W</b>: Wi-Fi, an ESP32-C5 over SDIO</td>
</tr>
</table>

Both have a full-size HDMI input (TC358743, up to 1080p30 or 720p60), a 240×240 display and a TF card slot. The USB-C port marked with a monitor goes to the computer for keyboard, mouse and virtual media; the EXT port takes power or an extension. Either port can power the Mini. See [hardware variants](docs/hardware-variants.md) for wiring and Wi-Fi setup, and the [JetKVM Mini docs](https://jetkvm.com/docs/devices/jetkvm-mini) for using it.

## Build and flash

Requires [ESP-IDF 6.0.2](https://docs.espressif.com/projects/esp-idf/en/v6.0.2/esp32p4/get-started/) and Node.js 22.

Build the web UI:

```sh
cd frontend/jetkvm-ui
HUSKY=0 npm ci
npm run build:device -- --outDir dist-p4
cd ../..
```

Build and flash the firmware for your variant:

```sh
# Ethernet
idf.py -B build-ethernet -DJETKVM_BOARD_VARIANT=ethernet build
idf.py -B build-ethernet -p /dev/ttyACM0 flash monitor

# Wi-Fi
idf.py -B build-wifi -DJETKVM_BOARD_VARIANT=wifi build
idf.py -B build-wifi -p /dev/ttyACM0 flash monitor
```

Once it boots, open the address shown on the device's display in a browser.

### Local WebRTC UDP port range

In Settings > Network, enter an inclusive range such as `49152-49159` in
WebRTC UDP ports, then save. Leave the field empty (default) for
automatic allocation. Ports 1024–65535 are accepted; prefer the dynamic/private
range 49152–65535. The setting persists across reboots and applies to
new WebRTC sessions; reconnect to use the new range.

The range applies to the Mini's local UDP sockets, not to the browser's ports,
an external STUN/TURN server or NAT mappings. IPv4 and IPv6 may occupy separate
ports; leave room for both and reconnection. If no port is left for IPv6, the
session uses IPv4 only. If no port is left for IPv4, the session does not
start; the Mini never binds a port outside the range. The settings page needs a
session, so do not limit the range to a port that the Mini already uses, such
as 51820 with Tailscale on. Ensure the firewall permits the selected range
before changing it. The range is stored separately from network settings, so
older firmware can still read the management configuration after a downgrade or
OTA rollback.

## Tests

```sh
tools/run_all_tests.sh
```

Runs the host tests after `idf.py reconfigure`. See [testing](docs/testing.md) for the device test suites.

## License

JetKVM's code is licensed under [MIT](LICENSE). Third-party notices are in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
