# JetKVM ESP32-P4 USB HID

This component owns the target-facing USB device on the ESP32-P4 USB 2.0 high-speed (UTMI) controller. It presents JetKVM-compatible HID functions and the virtual-media mass-storage (MSC) drive, with optional audio (speaker and microphone), camera (UVC) and OS Services interfaces. The separate USB Serial/JTAG controller stays reserved for the debug console and flashing.

## Interface

- `jetkvm_usb_hid_set_descriptor_configuration()` selects IDs, strings and enabled functions for the next `jetkvm_usb_hid_init()`. It is rejected unless the driver is stopped.
- `jetkvm_usb_hid_keyboard_report()`, `jetkvm_usb_hid_keypress()`, `jetkvm_usb_hid_absolute_mouse_report()`, `jetkvm_usb_hid_relative_mouse_report()`, `jetkvm_usb_hid_wheel_report()`, `jetkvm_usb_hid_mouse_move()` and `jetkvm_usb_hid_release_all()` send input.
- `jetkvm_usb_hid_remote_wakeup()` wakes a suspended host.
- `jetkvm_usb_hid_get_state()` and `jetkvm_usb_hid_get_configuration_snapshot()` report status.
- `jetkvm_usb_hid_drive_takes_medium()` tells `jetkvm_usb_service_present_medium()` whether a mount needs re-enumeration.

## HID functions

The device has these HID functions in this order: boot keyboard (with an LED OUT endpoint), absolute mouse with wheel and a relative pointer report, boot relative mouse, and a vendor-defined remote-wake interface. The wake interface is always present and its report descriptor is byte-identical to JetKVM's Linux `wake_hid` gadget. The keyboard can be disabled, and at most one of the two mice is present: the user's mouse mode selects it.

Interface and TinyUSB instance numbers are assigned densely in that order, and every report path resolves the saved function-to-instance map, so a disabled function never redirects reports into the next one. Wheel input and `jetkvm_usb_hid_mouse_move()` (the jiggler) go to the mouse that is present.

`jetkvm_usb_hid_keypress()` maps usages `0xE0`–`0xE7` to modifier bits and tracks all held keys separately from the six-key boot report. Seven or more held keys send six `ErrorRollOver` (`0x01`) usages.

## Constraints

- The build requires `CONFIG_TINYUSB_HID_COUNT=4`, the custom image-backed MSC backend, TinyUSB CDC off and the USB Serial/JTAG console on.
- TinyUSB gives the high-speed controller a transmit FIFO for IN endpoints 1 to 7 only. The keyboard, each mouse, wake, MSC, the microphone and OS Services have a fixed IN endpoint number; the speaker's OUT endpoint has the microphone's number. The camera takes the lowest IN endpoint number that the other functions leave free. The mouse that is off always leaves one, so every configuration fits.
- Descriptors live in two static banks. Reconfiguration builds the inactive bank, then selects it, so TinyUSB never points at caller-owned or rewritten storage.
- USB strings longer than 31 printable ASCII characters are rejected, because ESP TinyUSB would silently truncate them.
- The TinyUSB task is pinned to CPU0. The LED callback runs on it and must not block or send reports.
- Each report has a 20 ms deadline. A failed state change is not committed, so the caller can retry without losing a key-up or button-up.
- A host with no program that has the mouse open, such as a Linux text console, never takes a mouse report. When a mouse report has waited its deadline behind a report that is in flight for 200 ms, the next mouse reports fail at once with `ESP_ERR_NOT_FINISHED` until the host takes the report in flight. The HID worker does not retry these, so they do not hold up the key reports in its queue.
- `jetkvm_usb_hid_release_all()` sends only for interfaces that still have something pressed. Linux may not poll an interrupt-IN endpoint without an open consumer, so a redundant all-up report could stay busy indefinitely.
- `connected` means TinyUSB has seen a setup packet since bus reset; `mounted` means the host selected the configuration.
- Remote wake works only if the host enabled it before suspending. Concurrent wake calls do not queue. Success means the controller accepted the signal; a later `resume_count` increment confirms the host resumed.

## Virtual-media drive

The MSC interface has two logical units that the host has at all times: a CD-ROM drive and a removable disk drive. Some boot firmware reads the first unit only, so the first unit is the drive of the image that is mounted when the USB driver starts, and the CD-ROM drive when nothing is mounted. Only the order with the CD-ROM drive first names the MSC interface, so the two orders have different configuration descriptors and a Linux host that kept the device across a port reset probes it again. The drives expose only the mounted image, never the whole TF card. Local disk images whose size is a multiple of 512 bytes are writable; CD-ROM and HTTP images are read-only.

The host reads each unit's type from `INQUIRY` at enumeration and never asks again, so a unit never changes its type. A mounted image is the medium of the drive of its type, and the other drive is empty. Unmounting leaves both drives present without a medium.

A mount is a medium change, as when a card goes into a card reader. The USB device stays as it is, so the keyboard, the mice, audio and an OS Services session continue. The host finds the new medium when it polls the drive. Linux and Windows poll every second or two, with and without a medium, and macOS polls the disk drive. macOS stops polling the CD-ROM drive once it has found a medium in it, also after the Mini unmounts that medium, until something on the Mac ejects it. Hosts in boot firmware or suspend do not poll. So a mount re-enumerates the device when the host has not sent `TEST UNIT READY` or `GET EVENT STATUS NOTIFICATION` to the image's drive within the last 3 s, or has not polled it again since it found the drive's last medium. A re-enumeration briefly removes all interfaces and ends any OS Services session.

The drives reject `PREVENT ALLOW MEDIUM REMOVAL` with the prevent bits set, because the user removes the medium on the Mini, whatever the host asks. macOS stops polling a drive whose medium it has locked, and keeps polling a drive that rejects the lock.

Windows makes a drive of the second unit only for a device with a USB serial number string. A device with mass storage whose USB configuration has no serial number therefore reports its device ID, in upper case, as its serial number; the configuration keeps the empty value.

The drive reports each medium change once with UNIT ATTENTION 28h, and the host reads the capacity again. Linux sends `TEST UNIT READY` to a CD-ROM drive only when the drive is opened; its poll sends `GET EVENT STATUS NOTIFICATION`, which the CD-ROM drive answers with the same UNIT ATTENTION once per change. Each mount and unmount advances the medium generation in `jetkvm_virtual_media`. Until the host has seen the current generation, `READ(10)`, `WRITE(10)` and `READ CAPACITY` fail, so a command meant for a previous image never touches the new one.

Writable media advertise a write cache through the Caching mode page. The host then sends `SYNCHRONIZE CACHE` at fsync and eject, which succeeds only after the image syncs. MSC telemetry appears in `/webrtc/stats` under `usbHid` (`mscWrite`, `mediaWrite`, `mediaRead`).
