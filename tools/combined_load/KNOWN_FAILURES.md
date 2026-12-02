# Known failures

Faults of the Mini that the combined-load walk meets. A section is of one of three kinds:

- **Tolerated breakage:** entries in `ethernet/known-failures.jsonc` or `wifi/known-failures.jsonc` link to the section, and the walk passes with the fault.
- **Breakage that fails the walk:** no entry tolerates the fault ([kf-503](#kf-503), [kf-504](#kf-504)).
- **Slow spot:** the Mini is slow and nothing breaks ([kf-287](#kf-287), [kf-296](#kf-296), [kf-306](#kf-306), [kf-349](#kf-349), [kf-386](#kf-386), [kf-500](#kf-500)). The walk's report counts it under `USABILITY`. It has no entry.

<a id="kf-240"></a>

## kf-240: TF-card uploads disturb video and other services, mostly on the Wi-Fi Mini

### Problem

While a browser uploads a file to the TF card, video and other services slow down, much more on the Wi-Fi Mini.

- **Wi-Fi Mini:** video pauses for the upload ("Video paused" overlay). Without the pause, video ran at 0 to 14 fps with freezes of 3 to 20 s. With it, most `GET /webrtc/stats` requests get no answer within 0.9 s, MQTT status is a few seconds late, and the Mini sometimes refuses the OS Services sender's update-check connection.
- **Ethernet Mini:** one freeze of about 0.3 s at the start, then 27 to 29 fps. Stats requests sometimes wait over 1 s, keys are held up for about 1 s at a time, and the host's sound has gaps.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` and look at the states with `upload` on.

### What is known

- On the Wi-Fi board, `JETKVM_UPLOAD_PAUSES_VIDEO` (`main/main.c`) sets the `WEBRTC_VIDEO_PAUSE_STORAGE_UPLOAD` source while an upload writes. With the pause, no packets are lost.
- The pause does not make the Wi-Fi Mini reachable. Both cores are about half idle and the HTTP server is free. Requests wait in the SDIO path to the radio coprocessor: the upload's receive traffic holds that bus, and the TF card shares the SDMMC controller. The card takes only about 20 % of the upload time.
- On the Ethernet Mini, the stats delays came from the access lock, which the upload writer held across each card write. The writer now uses a separate gate (`http_upload_gate.c`). This is not measured again. The lock does not explain the sound gaps or the first freeze.
- An upload that stops midway keeps video paused until the Mini ends the upload.

### Next steps

- Measure the Ethernet Mini again with the upload gate.
- Find what in the Wi-Fi receive path (ESP-Hosted, lwIP, shared SDIO bus) delays other traffic, and whether uploads can be paced.
- End an interrupted upload faster on the Wi-Fi Mini.

<a id="kf-268"></a>

## kf-268: A mount that re-enumerates USB ends the OS Services session and stops service video for 6 s

### Problem

When a user mounts an image while the browser shows service video, video stops for about 6 s and the OS Services session ends and comes back. The terminal and file transfer pause, a file in transfer and the clipboard round fail, and about 0.8 s of keys and mouse moves are lost. Then video has a few freezes of about 0.3 s. With HDMI capture as the source, a mount does not stop video. An unmount never does.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` and look at mount changes (`tfMountCdrom`, `tfMountDisk`, `httpMountDisk`, `httpsMountDisk`) while `osVideo` is on.

### Cause

The Mini is one USB device with eight interfaces, one of them mass storage with a single drive. The host learns from `INQUIRY` whether the drive is a CD-ROM drive or a disk, and learns a new type only by enumerating again. So a mount that changes the type calls `jetkvm_usb_service_reenumerate()`, and the host removes all eight interfaces, OS Services included. A disk mount re-enumerates even with the same type, because macOS stops asking a disk drive for its medium after it has had one. Only a CD-ROM image into a CD-ROM drive that the host polls is a medium change without re-enumeration.

With a Linux PC as host, the USB outage is about 0.8 s. The sender takes the rest: about 2 s until systemd restarts it, and about 4 s until it registers video again. With a Windows PC as host, a re-enumerating mount takes about 3 s.

### What is known

A proposed change gives the host a CD-ROM drive and a disk drive at all times and rejects the host's medium lock. With it, the session stayed up for every mount of the walk on Linux, macOS and Windows. One macOS case remains: after the Mini unmounts a CD-ROM that the Mac did not eject, the next CD-ROM image needs a re-enumeration.

### Next steps

- Review and measure that change on all three host systems.
- Make the sender reconnect and register video faster after a re-enumeration.

<a id="kf-269"></a>

## kf-269: A host reading a URL mount nearly halves the OS Services terminal and file transfer speed

### Problem

When the host reads an image mounted from a URL while an OS Services session carries a terminal and a file transfer, both lose about 45 % of their speed. On the Ethernet Mini, the terminal falls from about 475 to 262 kB/s and the file transfer from about 238 to 131 kB/s. A TF-card mount costs about 20 %. Each load alone runs at full speed.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` and look at the states with `httpMountDisk` or `httpsMountDisk` beside `osTerminal` and `osFiles`.

### What is known

The peer task carries video, the terminal and the file transfer. It has core 1 almost to itself and gets no less CPU time during the mount, but each call costs more. Most of its time is spent waiting for code from flash. Code runs from flash through a 128 KiB L2 cache that both cores share. The mount's tasks on core 0 (`usb_msc_read`, the network stack, TinyUSB, `tf_prefetch`) evict the peer task's code. Cache counters and cost per call rise together.

Current firmware reduces the effect. The peer task sends a finished HDMI frame after each loop step, so video keeps 29 to 30 fps during a mount. The L2 cache uses 64-byte lines and reads flash on four data lines when the chip allows it. The 45 % was measured before four-line reads.

`usb_msc_read` also inherits the priority of `tcpip`, most likely through the lwIP core lock. `tcpip` and `emac_rx` have no core affinity, so they may run on core 1 above the peer task. This is not measured.

The known failures of both boards tolerate a slow terminal and file transfer during a URL mount, and late keys with a macOS PC as host.

### Next steps

- Measure the URL mount state again on current firmware.
- Record which core `tcpip` and `emac_rx` run on during a URL mount, and test pinning them to core 0.

<a id="kf-272"></a>

## kf-272: On Wi-Fi, a terminal and a file transfer together make keys late and slow service video

### Problem

On the Wi-Fi Mini, an OS Services session with a terminal and a file transfer at the same time makes keys and mouse moves reach the host late, and keeps service video well under 30 fps. The Ethernet Mini has no late keys in this state.

To reproduce, run `tools/combined_load/run.sh <bench>` on a Wi-Fi Mini and look at the states with `osTerminal`, `osFiles` and `hid` on, with and without `osVideo`.

### What is known

The limit is the peer task, which receives everything from the browser and sends video, session output and key reports. It has no idle time here, and each packet is expensive:

- A DTLS record costs about 0.3 ms to decrypt or encrypt, whatever its size.
- `lwip_sendto` costs about 0.33 ms.
- SCTP answers each data packet with a SACK, which costs both again.

A key waits in the same socket as the file transfer, then waits again until the task sends the key report.

The peer task wakes for each datagram, polls without `select()`, sends key reports first, limits session output per step, and sends a finished HDMI frame after each long step. With HDMI video, video runs at about 28 fps and no key was late with a Linux PC as host.

With service video, keys are still late. With a terminal, a file transfer and the clipboard, about 4 % of keys took over 80 ms, and service video ran at about 14 fps. A second receive step per service video pass cut late keys by about 90 % but cost about 2 fps. A mouse sending 125 moves per second lost 1.4 to 2 % of its moves.

The Wi-Fi known failures tolerate late keys and low service video here.

### Next steps

- Send one SACK per receive step instead of per packet. This raised the file transfer by a quarter in a test. Check it against the SCTP rule of one SACK for at least every second packet.
- Make small AES-GCM records cheaper; the hardware path allocates DMA descriptors per record.
- Decide whether keys get priority over service video frames.

<a id="kf-287"></a>

## kf-287: At 1080p30 the encoder needs more than a frame time beside a session or an upload

### Problem

At 1920x1080 and 30 fps, the H.264 encoder takes longer than one frame time when an OS Services session carries a terminal and a file transfer, or when an upload to the TF card runs. The encoder falls behind capture and drops frames. On the Ethernet Mini, HDMI video runs at 30.0 fps alone, about 29.3 fps beside a session and about 28 fps beside an upload.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` with a 1080p30 HDMI source and look at `encodeMs` in the states with `osTerminal` and `osFiles`, or `upload`.

### What is known

A frame at 30 fps lasts 33.33 ms. Encode time per frame from `/webrtc/stats`:

| State, HDMI video at 1080p30 | Encode time per frame |
| --- | --- |
| alone | 32.9 ms |
| terminal and file transfer | 33.4 to 33.6 ms |
| upload to the TF card | 34.8 ms |

Almost all of this is hardware time; software is under 0.3 ms per call. Keyframes are not slower. The Wi-Fi Mini has the same times alone and beside a session, and pauses video during an upload.

The limit is the PSRAM bus. Video DMA uses most of it, so the encoder needs 97 % of a frame time with video alone. A CPU loop does not slow the encoder, but a `memcpy` in PSRAM at about 15 MB/s raises hardware time to 35.9 ms and drops video to 24 to 26 fps. A higher AXI arbiter priority for the encoder's DMA did not help. The same shared memory also slows the peer task ([kf-272](#kf-272), [kf-269](#kf-269)) and the session with sound on ([kf-326](#kf-326)).

The known failures of both boards tolerate the higher encode time beside a session, an upload and an HTTPS mount.

### Next steps

- Reduce CPU data traffic to PSRAM on the session path, for example with hot buffers in internal RAM.
- Decide what the Mini does at 1080p30: accept about 29 fps beside a session, lower the encoder's work per frame, or cap the mode.

<a id="kf-296"></a>

## kf-296: One HDMI encoder call takes 54 to 84 ms at some changes of state

### Problem

One H.264 encoder call for an HDMI frame at 1080p30 sometimes takes 54 to 84 ms instead of about 33 ms. It comes with a change of state, not during a steady load. When it falls into the second in which a switch to service video starts beside a terminal and a file transfer, that second's mean `encodeMs` rises to 35 to 36.4 ms and the walk fails.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` and look at `encodeMs` where `osVideo` turns on beside `osTerminal` and `osFiles`.

### What is known

On the Ethernet Mini, a call above 50 ms occurs:

- 11 to 17 s after each restart.
- In the second the Mini connects to the cloud, in every walk.
- At the start of a switch to service video beside a session, in about 1 of 8 switches.

On the Wi-Fi Mini with a Windows PC as host, it also occurs when the sound turns on or off beside a terminal and a file transfer, in about 1 of 12 switches. Not seen with a Linux PC as host.

The second in which a switch starts has only about 20 frames, because the Mini stops the HDMI encoder during the switch, so one long call causes the whole rise. The browser counts no freeze, and keys and transfers are not affected.

In [kf-287](#kf-287), each frame is 0.6 to 2 ms longer for as long as a load lasts. Here a single call is 20 to 50 ms longer.

The cause is not located. Whether a flash write falls into the long call is not checked.

The known failures of both boards tolerate this for 2 s at the switch to service video, and at the sound switch with a Windows PC as host.

### Next steps

- Log each call above 50 ms with the times of its start, the frame-done interrupt and the return to the encoder task, to separate a late interrupt from a late wake-up.
- Compare those times with the console to find which step runs then, starting with flash writes.

<a id="kf-306"></a>

## kf-306: Windows host: clipboard rounds take up to 0.9 s at the end of a switch to service video

### Problem

With a Windows PC as host, a clipboard round takes 0.3 to 0.9 s for up to 4 s at the end of a switch to service video, while the OS Services session also carries a terminal and a file transfer. A clipboard round is the time to set the host's clipboard through the Mini and read it back. The walk allows slow rounds (over 350 ms on the Wi-Fi Mini) for 3 s in a row, so it fails on `clipboardMs` in about 1 of 3 walks.

To reproduce, run `tools/combined_load/run.sh <bench>` with a Windows PC as host and look at `clipboardMs` where `osVideo` turns on beside `osTerminal`, `osFiles` and `osClipboard`.

### What is known

The slow rounds come in the last 2 to 4 s of the switch, when the source has become the sender's service video and its first frames arrive. Rounds before and after take 50 to 180 ms.

With a Linux PC as host, the same seconds also have rounds of up to about 0.9 s, but for at most 2 s, which the rule allows. With a macOS PC as host, the walks stay within the rule.

The cause is not located. The time may be spent on the host: in these seconds the sender starts its service video, and the same sender answers the clipboard request.

The Wi-Fi known failures allow rounds of up to 700 ms for 6 s during the switch with a Windows PC as host.

### Next steps

- Record on the host when the sender receives the clipboard request and when it answers, next to the start of its capture.
- Run the switch beside the clipboard alone, without the terminal and the file transfer, to see whether the session's load is necessary.

<a id="kf-317"></a>

## kf-317: Wi-Fi Mini: short bursts of lost video packets freeze video beside an OS Services session

### Problem

On the Wi-Fi Mini, the browser sometimes counts a few video packets as lost in one second while an OS Services session carries a terminal and a file transfer, and video can freeze for a moment. The walk allows no lost video packet outside an upload, so it fails. This occurs with Linux and Windows PCs as hosts, in about 1 of 4 or 5 walks.

To reproduce, run `tools/combined_load/run.sh <bench>` several times on a Wi-Fi Mini and look at lost packets and freezes in the states with `osTerminal` and `osFiles` on.

### What is known

The events have three forms:

- **Repaired loss:** 3 to 5 packets lost in one second. The browser sends a NACK, and the lost count goes down by the same number in the next second, so the packets arrived late. Video keeps 28 to 29 fps, no freeze.
- **Short freeze:** one freeze of 200 to 350 ms with at most one lost packet, with NACKs in most seconds around it.
- **Burst:** up to 28 lost packets over a few seconds, freezes of up to 1.1 s, 11 to 16 fps, late or lost keys and mouse moves, the file transfer near zero, clipboard rounds of several seconds, and once a sound gap. In one burst, jitter rose from 7 ms to 33 to 66 ms.

Bursts occur beside service video, right after service video returns from a mount, and beside HDMI capture with a session or with only the sound on. Service video has no keyframe until the browser asks for one, which may explain longer freezes there. This is not measured.

The cause is not located. It can be the radio link alone; the recordings have no link measurements. The Wi-Fi known failures tolerate the first two forms. A burst still fails the walk and names this issue.

### Next steps

- Record the Mini's Wi-Fi counters (retries, RSSI, rate) each second in `/webrtc/stats` and compare seconds with and without lost packets.
- Decide whether the Wi-Fi Mini accepts a small number of lost packets that a NACK repairs.

<a id="kf-320"></a>

## kf-320: Video freezes for about 0.3 s right after a switch to service video

### Problem

When the Mini switches from HDMI capture to service video, the browser counts one freeze of about 0.3 to 0.4 s as the switch finishes. Chrome counts a frame that arrives more than about 150 ms after the previous one as a freeze.

With the Wi-Fi Mini and a Windows PC as host, the freeze followed 23 of 24 switches in 12 walks. It followed about half of the switches with a Linux PC as host, and a third to a half of the switches in lists that switch repeatedly on the Ethernet Mini.

To reproduce, run `tools/combined_load/run.sh <bench>` and look at freezes where `osVideo` turns on.

### What is known

A switch takes 5.5 to 7.3 s. The freeze falls between about 1 s before and 1.2 s after the browser decodes 25 fps again, so it is one late frame shortly after the new stream starts. It occurs with the session alone and beside a terminal, a file transfer, the clipboard, keys and the cloud.

In the same seconds the stream bursts to 6 to 13 Mbit/s for about 2 s. In one walk the browser counted 533 lost video packets in the second of a 403 ms freeze. No other walk lost a packet.

The walk pauses its freeze check during a switch, so the freeze fails a walk only when it lands in the first sample after the pause (1 of 12 walks). With a Windows PC as host, the known failures also name this issue for late or lost mouse moves during the switch.

The cause is not located.

### Next steps

- Record frame arrival times around the switch to find whether the gap is in the sender's frames, the Mini's hand-over, or the browser's start of the new stream. `guestVideo` in `/webrtc/stats` and the sender's log cover the first two.
- Check whether the burst after the switch delays the late frame.
- Count the freeze with Linux and macOS hosts in the same way.

<a id="kf-326"></a>

## kf-326: With the sound on, an OS Services session loses a third to a half of its speed

### Problem

When the Mini sends the host's sound to the browser, an OS Services session beside it slows down. In the first measurements, the terminal and file transfer lost about a third of their speed on the Ethernet Mini and almost half on the Wi-Fi Mini, and clipboard rounds took two to four times as long. Speed returns within about 3 s after the sound stops. With a macOS PC as host the effect is larger and has audible gaps. With a Linux PC as host the browser sometimes conceals up to about 45 ms of sound per second.

To reproduce, run `tools/combined_load/run.sh <bench>` and compare the states with `audio` on and off beside `osTerminal`, `osFiles` and `osClipboard`.

### Cause

The Opus encoder's work causes the slowdown. With that work removed, and the USB stream, 50 packets per second and playback unchanged, the Ethernet Mini's terminal went from 311 to 459 kB/s, close to 476 kB/s without sound.

### What is known

Core 0, where the encoder runs in `usb_audio`, is not saturated. `webrtc_peer` on core 1 makes about half as many passes per second while the encoder runs. The likely explanation, not proven, is the 128 KiB L2 cache that both cores share: the encoder evicts the peer task's code 50 times per second.

- Encoder priority, complexity or bitrate changes did not help.
- The encoder's stack in internal RAM gave back 11 to 16 %.
- Faster flash reads gave back 32 to 37 %.

The Mini now encodes mono at 64 kbit/s, and the cache reads flash on four data lines when the chip allows it.

An entry in `ethernet/known-failures.jsonc` tolerates up to 2 lost keys with a macOS PC as host.

### Next steps

- Measure again on all test setups with mono and four-line flash reads, and update the known failures.
- If the macOS case remains, find what is different there, for example the host's audio stream format or timing.
- Consider the encoder's 40 KiB stack in internal RAM, if memory allows with a session running.

<a id="kf-349"></a>

## kf-349: Service video drops to 15 fps after a mount although the sender is far under its target

### Problem

Service video can drop to 15 fps for many seconds after a mount, although the sender sends far less than its bitrate target. In one walk on the Ethernet Mini with a macOS PC as host, the stream restarted after an HTTP disk mount. The target fell from 12,000 to 6,000, 3,000 and 1,500 kbit/s within 4 s, and service video ran at 15 fps until the next mount 9 s later. The sender sent about 1 Mbit/s at 25 to 30 fps the whole time.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` with a macOS PC as host and look at the service video target and frame rate after `httpMountDisk` changes while `osVideo` is on.

### Cause

The Mini lowers the target when frames wait for a send slot for a large share of several consecutive 1 s intervals (`video_estimate()` in `os_services_session.c`). The new estimate is a percentage of what was sent, and one step cuts the target by at most half (`os_services_video_rate.c`).

After a mount, frames wait for a reason other than bitrate: 244 to 680 ms per second for 6 s at 1 Mbit/s. A lower target does not change what a sender far below its target sends, so the waits continue and the target halves again. Below 3/16 of the static target (2,250 kbit/s at 2560x1440), the frame rate cap halves to 15 fps.

### What is known

In two days of recordings on one test setup, 59 of 160 recordings with service video had one cut, 11 had two, and 2 had three cuts with the frame rate halved.

### Next steps

Choose one change:

- Slot waits do not take the target below the frame-rate threshold while the sender sends less than its target. Cuts above the threshold stay.
- Slot waits cut nothing while the sent rate is under half the target. This also removes the cuts to 6,000 and 3,000 kbit/s, and the cuts on a Wi-Fi Mini with a Windows PC as host (about 4 Mbit/s sent for a 12,000 kbit/s target).

<a id="kf-364"></a>

## kf-364: Service video stops for about 300 ms after it starts because the sender restarts its stream

### Problem

When a user turns service video on, the picture starts after about 3 to 4 s. In about half of the switches it then stops for about 300 ms within 2 s of its first frame, sometimes twice, about 1 s apart. This occurs on the Ethernet Mini and the Wi-Fi Mini with Linux PCs as hosts.

To reproduce, run `tools/combined_load/run.sh <bench>` with a Linux PC as host and look at freezes and stream resets where `osVideo` turns on.

### Cause

Each stop is a new stream that the sender starts by itself. The Mini receives a `video.status` with the reset flag, starts a new video epoch, and asks for a keyframe. The request is a result of the new stream: on Linux, `keyframe_request` only forces the next frame to be an IDR frame. The network, browser requests, the peer task and the bitrate rule are ruled out.

**X11:** the sender reopened its capture each time the X server flipped between two framebuffers that differed only in their tiling modifier. A reopen drops capture and encoder, sleeps 100 ms and opens both again, about 230 ms until the next keyframe. The sender now keeps the stream when only the modifier changes. With it, six switches had no extra reset and took 3.9 to 4.2 s instead of 4.1 to 6.2 s. The Ethernet known failures no longer excuse the stop. An entry for late keys during the switch remains.

**GNOME on Wayland:** the sender opens capture about 0.24 s before mutter sets the KVM display's new mode. Capture starts at 1920x1080 and is rebuilt at once for 2560x1440. The sender's once-a-second mode check then reconfigures it again about 1.1 s later. This gives three resets per switch.

### Next steps

- Confirm on the Ethernet Mini that a sender release with the modifier change removes the stops, then revisit the late-key entry.
- Make the sender open capture only after the KVM display has its final mode.
- Optionally drop the 100 ms sleep from a routine reopen, which makes a stop about a third shorter.

<a id="kf-386"></a>

## kf-386: Terminal output is about 300 ms late while an update downloads beside an HTTPS image mount

### Problem

A user has an HTTPS image mounted as a CD-ROM (Virtual Media, URL) and the host reads it. A light OS Services terminal is open, and a firmware update downloads in the background. While the update downloads, the terminal's output arrives 200 to 350 ms late, against 120 to 190 ms before and after the download. This occurs on the Ethernet Mini with Linux and macOS PCs as hosts, for 1 to 12 s at a time.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` and look at the terminal's line age in the update step with `httpsMountDisk` and `osTerminalLight` on.

### What is known

The image's connection and the update's download can both be open at the same time, and the walk shows no refused read of the image during a download. A refused read fails the walk.

In the seconds with late terminal lines, no TLS request waits and none is refused. So the delay does not come from the memory reservation for TLS connections. Which task the terminal's output waits for is not known.

### Next steps

- Record the Mini's console and per-task run times during such a download to find what the terminal's output waits for.
- Decide whether a delay of about 300 ms during a download is acceptable.

<a id="kf-425"></a>

## kf-425: A key is late when the Ethernet Mini reconnects to its MQTT broker over TLS after a restart

### Problem

A user has MQTT with TLS on an Ethernet Mini. The Mini restarts, for example after a firmware update, and the user types within the first half minute. One key reaches the host late, and up to three mouse moves do. The walk reaches this state after its first update, when keys start about 23 s after boot.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` on an Ethernet Mini with MQTT over TLS, and look at key latency in the first seconds of `hid` after the first `ota` step.

### What is known

In six walks with MQTT over TLS, with Linux and macOS PCs as hosts, each walk had one late key after the keys started. In each, the first MQTT status after the restart arrived 0.3 to 1.4 s after the keys started. Twelve walks without MQTT had no late key.

After this restart, the first MQTT status comes about 24 s after boot, 10 s later than after the second restart. That is one reconnect interval: the first memory reservation for the TLS connection (`mqtt-reconnect`) is refused and the second is admitted. So the TLS handshake and the publication of states and Home Assistant discovery messages fall into the second with the late key. A TLS handshake beside an open session is known to stop video briefly. Whether the handshake or the publication delays the key is not measured.

The Wi-Fi Mini's first status comes about 27 s after boot, and the Wi-Fi walks have no late key in that window.

An entry in `tools/combined_load/ethernet/known-failures.jsonc` accepts this fault.

### Next steps

- Record task load and HID write times in the second of the reconnect, with only that step's states on.
- Repeat with MQTT over plain TCP to separate the handshake from the publication.

<a id="kf-465"></a>

## kf-465: Wi-Fi, Windows host: keys and mouse moves are late and lost about 3 s after service video ends

### Problem

On the Wi-Fi Mini with a Windows PC as host, keys and mouse moves are late, and some moves are lost, about 2 to 4 s after service video ends while input continues. A user who turns service video off while typing sees keys and pointer stall for a moment. In two walks, each second of that window had up to 2 late keys, up to 9 late mouse moves and up to 6 lost mouse moves. No video packet was lost. It ends before the switch back to HDMI capture finishes, which takes about 4.7 s.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` on a Wi-Fi Mini with a Windows PC as host. The walk turns off `osTerminal`, `osFiles` and `osClipboard`, then turns off `osVideo` while `hid` keeps sending keys and mouse moves, with `tfMountCdrom` and `cloud` on.

### What is known

The same change with a Linux PC as host had no late or lost input, and the Ethernet Mini passed. The opposite change, the switch to service video while typing, has late and lost moves on the same Windows host 2 to 4 s after it starts ([kf-320](#kf-320)). So both directions disturb input on Windows over Wi-Fi, at about the time the Mini rebuilds HDMI capture. Whether the Mini or the host delays the reports is not known.

An entry in `tools/combined_load/wifi/known-failures.jsonc` accepts the lost keys with a Windows PC as host, based on these two walks.

### Next steps

- Record the Mini's HID write times and data-channel timing during the change, to find whether the Mini or the host delays the reports.
- Repeat the change several times with a Linux PC as host to confirm that only Windows shows it.

<a id="kf-500"></a>

## kf-500: Ethernet Mini: clipboard rounds take about 1 s after a disk mount beside a full OS Services session

### Problem

On the Ethernet Mini, a clipboard round takes 0.8 to 1 s about 10 s after a disk mount. The OS Services session has the terminal, a file transfer and the clipboard on. It happens with MQTT and cloud on, and with HTTPS and Tailscale on.

| Walk | After `httpMountDisk on` | After `tfMountCdrom on` |
| --- | --- | --- |
| Third of six | 986 ms | 965 ms |
| Fifth of six | 921 ms | 989 ms |
| Sixth of six | 815 ms | normal |

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` and look at `clipboardMs` after the mounts while `osTerminal`, `osFiles` and `osClipboard` are on.

### Next steps

- Check whether the mount's USB re-enumeration ([kf-268](#kf-268)) or the host reading the new drive ([kf-269](#kf-269)) delays the clipboard round.

<a id="kf-503"></a>

## kf-503: The Mini closes HTTPS connections on its Tailscale address for about 3 s after it joins

### Problem

After Tailscale turns on and the Mini reports that it runs, a browser that opens `https://<Tailscale address>/` gets `ERR_CONNECTION_CLOSED`. The Mini accepts the TCP connection and ends it during the TLS handshake. About 3 s later the same address serves the page.

The walk loads the page once when `tailscale on` is done, and that change failed in 3 of 10 full walks in a row on the Ethernet Mini. A probe that connected every 2 s after `tailscale on` got an unexpected end of file in the handshake for about 3 s.

No entry tolerates this fault: a walk that meets it fails.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` with HTTPS on and look at the change `tailscale on`.

### Next steps

- Find what ends the handshake in that window: the HTTPS listener on the Tailscale interface, the certificate for the Tailscale address, or the memory reservation for a TLS connection.
- Report Tailscale as running only when the Mini serves a connection on its Tailscale address.

<a id="kf-504"></a>

## kf-504: After a mount, the OS Services session sometimes does not come back

### Problem

A mount that re-enumerates USB ends the OS Services session ([kf-268](#kf-268)). The session usually comes back in 6 to 10 s. In 2 of 39 full walks it did not come back: service video stayed off, the terminal and the file transfer sent nothing, and the clipboard round stayed wrong. It happened once on each board, after `tfMountCdrom on` and after `httpMountDisk on`, with a Linux PC as host.

In both walks the host's kernel log has the USB disconnect of the Mini at the mount and a new enumeration 2 s later. Which side then fails to start the session again, the sender or the Mini, is not known.

No entry tolerates this fault: a walk that meets it fails.

To reproduce, run `tools/combined_load/run.sh <bench> --list=full` several times and look for `serviceVideo` at 0 for longer than the 12 s that the [kf-268](#kf-268) entry tolerates.

### Next steps

- Keep the sender's log and the Mini's console of such a walk, and find which side does not reconnect.
- Check whether the change proposed in [kf-268](#kf-268), which removes the re-enumeration, removes this fault too.
