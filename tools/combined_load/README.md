# Combined load

Runs several Mini features at once (video, audio, virtual media, uploads, OS Services, cloud, MQTT, Tailscale, WireGuard, an update, ...) and checks every second that none of them breaks. It also counts how often and for how long the Mini is slow enough for a person to notice.

## Running

```sh
tools/combined_load/run.sh <bench>                # runs `short` (default)
tools/combined_load/run.sh <bench> --list=full    # runs `full`
```

`<bench>` is a bench file in `tools/benches/` (see `example.env`). The script builds this checkout for the bench's board, installs it if the Mini runs another build, and runs the `short` list by default. Before that list it installs a second build and runs `vpnUpload` on it. The run fails if either list fails.

With an existing image:

```sh
node tools/combined_load/runner/run.mjs <bench> --image=<file> [--install] [--release-layout-image=<file>] [--list=short|full|vpnUpload] [--without=<variable>,...] [--out=<dir>] [--plain-cloud]
```

With `--release-layout-image`, which needs `--install`, `vpnUpload` runs on that image before the list of `--list`. Build that image with `runner/build.mjs <bench> <dir> --memory-owners-off`.

`--without=ota` skips the update; `--without=upload,tfMountCdrom,tfMountDisk` suits a Mini without a TF card; `--without=https` runs the HTTPS states over HTTP instead, and without the camera and the microphone where Tailscale or WireGuard is on: the browser shares them only on a secure page, and over HTTP it treats only the Mini's LAN address as one. Set `JETKVM_SENDER_URL` and `JETKVM_SENDER_SHA256` to test your own OS Services sender build.

Requirements: the Mini in no-password mode with a TF card (1.1 GiB free), and with the USB devices microphone and camera on (the lists have them). No VNC password may be set on it, because a run cannot put it back. The tool moves only the absolute mouse, so the absolute mouse must be on and the mouse mode absolute, as they are by default. A host reachable over SSH (`JETKVM_REMOTE_HOST` or `JETKVM_COMBINED_LOAD_HOST`) with a signed-in desktop, `curl`, `python3` and Chrome; on the machine running the tool, Chrome, `frontend/jetkvm-ui/node_modules`, `docker buildx`, OpenSSL 3 and, for HTTPS states, Node.js 22.19+ or 24.5+ (`tls.setDefaultCACertificates`). `runner/hosts.mjs` has the per-OS host details.

## Lists

`lists.jsonc` defines three lists:

- `short` (default): packed states covering peak contention across HDMI, `osVideo`, cloud, MQTT, OS Services, HID, mounts, audio, packet loss, upload, Tailscale, WireGuard, and HTTPS (no OTA), VNC viewers, and a video call (`video`, `hid`, `audio`, `microphone`, `camera`). Two short states with only video come before and after the WireGuard state, because a VPN change loads the page from another address and ends the loads that run in the page. It ends with everything off for 135 s, so that the memory that each feature keeps is judged.
- `full`: many combinations of two or more features, beside both HDMI and `osVideo`. It does not have every pair of features, for example `mqtt` or `cloud` with a VPN. First half runs over HTTP (including the `tlsReserveMin` update-check series and takeover); second half turns HTTPS (`self-signed` on port 443) on from the Tailscale and WireGuard blocks through the final OTA.
- `vpnUpload`: an image upload with Tailscale on and one with WireGuard on, with the camera on in the USB devices. An upload needs 5.56 MB of free PSRAM. The memory count per task of a bench build takes 0.40 MB, and with Tailscale on the Mini then refuses the upload. So this list runs on a build without the count, which has the memory layout of a release.

The Tailscale states need the machine running the tool to be in the Mini's tailnet. `JETKVM_TAILSCALE_AUTH_KEY_FILE` names a file with an auth key, and the tool removes the key from the Mini after the states. Without the variable, the tool uses the identity that the Mini has and keeps it and any stored key. Without both, it leaves the Tailscale states out.

The WireGuard states need Linux, Go and `sudo` without a password on the machine running the tool, which starts a WireGuard server of its own (`tools/wireguard_peer`) on an unused UDP port that the Mini must reach. Without them, the tool leaves these states out. Tailscale and WireGuard are never on at the same time, because the Mini refuses it.

Give the Mini's HTTP address in `JETKVM_URL` (the lists enable HTTPS themselves). A Mini with a custom certificate is refused; a Mini without the `tls` capability falls back to HTTP. After a run, HTTPS mode is Disabled.

## VNC

`vncH264`, `vncJpeg` and `vncZrle` turn the Mini's VNC server on with a password of the run and connect one viewer that takes that encoding. The Mini has one remote user at a time, so the viewer ends the session of the tool's page. The page keeps its address, and when the viewer goes off it takes its session back with "Use Here". Beside a viewer a state can have only loads that do not run in the page or call the Mini through it, and nothing else changes while one is on; the unit tests check this. With Tailscale or WireGuard on, the viewer connects to the Mini's address in the VPN, so its picture shows that the VPN carries data.

The viewer presses a key four times a second. The walk fails when the viewer loses its connection, gets no data for more than 5 s, or the host does not see one of its keys within 3 s. On the Wi-Fi Mini an upload pauses all video, and the walk fails if a viewer gets a picture then. Only the H.264 viewer has states with `osVideo`, because the other encodings show a notice instead of the sender's picture.

`hostMode60` sets the host's display to 1280x720 at 60 Hz, the Mini's only mode above 30 Hz. Like `hostModeChange`, it needs a Linux or Windows host.

## Camera and microphone

`camera` and `microphone` share the tool browser's fake camera (Chrome's moving test picture) and fake microphone (a steady 440 Hz tone, with the browser's voice processing off) with the host, through the host media menu of the Mini's page. While one is on, the target page on the host opens the Mini's camera (1280x720, 30 fps) or microphone and reports the frames per second, the longest time between two frames, the level of the sound and its silent milliseconds. The Mini's `getCameraState` and `getMicrophoneState` give the rejected frames, the underruns and the skipped and concealed samples.

## Criteria and known failures

`<board>/criteria.jsonc` has three parts:

- `breakage`: a breach fails the walk. Something stops, is lost, is wrong or does not fit in memory. Examples: the Mini restarts, a key does not reach the host, a file arrives corrupt, video shows no frame for more than 5 s.
- `usability`: a breach is a glitch that a person notices. Examples: video under 20 fps, a freeze over 500 ms, a key that takes over 150 ms. A glitch does not fail the walk. The report counts the glitches and their seconds for each rule.
- `changes`: the measures that a change pauses while it switches. A change has 60 s to finish, or the `finishSeconds` of its rule. The time that a change takes fails no walk; the report names the three slowest changes.

A walk fails on a breach of a breakage rule, on a change that fails, does not finish or does not settle in 60 s, and on a protocol error in the sender's log.

Pointer moves travel over an unreliable data channel, so the walk does not fail on single lost moves. It fails when the host gets fewer than half of the moves of a second.

`<board>/known-failures.jsonc` has the breaches of breakage rules that the walk tolerates while a section of `KNOWN_FAILURES.md` or an open issue describes them. An entry with `"fails": true` still fails the run, and the report names its section or issue. No entry tolerates a glitch.

```jsonc
{ "issue": "https://github.com/jetkvm/mini/blob/main/tools/combined_load/KNOWN_FAILURES.md#kf-<n>",
  "while": { "osVideo": true, "httpMountDisk": true },
  "measure": "serviceVideo", "tolerateSeconds": 12 }
```

## Memory per feature

A bench build counts the heap bytes that each task has allocated and not freed (`components/jetkvm_memory_owners`), and the stats answer gives the counts. `MEMORY_FEATURES` in `runner/judge.mjs` names the tasks of each feature. The walk checks two things:

- Fit: with everything on, the free memory stays over the floors (`freeInternalLowWater`, `freeDmaLowWater`, `freePsramLowWater`). The report gives the peak of each feature: the sum of the highest counts that its tasks had since the Mini started. The tasks can have their highest counts at different times, so the peak is an upper limit.
- Give back: after a feature turns off, its tasks hold no more bytes than the fewest that they held while it was off before (`<feature>MemoryKeptBytes`).

Limits of the check:

- It judges a feature from 125 s after it turned off. lwIP holds the control block of a closed TCP connection for 2 minutes.
- A feature may keep up to 1023 bytes. For example, a settings write can add a 128-byte index block to NVS, which counts for the task that wrote.
- Tasks that several features use (`httpd`, `tcpip`, `main`, ...) belong to no feature, and the check does not judge them.
- After a restart of the Mini, a feature is judged from the second time it is off.
- The count costs about 400 KiB of PSRAM and a table access for each allocation and free. A release build has no count.

## Report

Each list writes `recording.jsonl` and `report.txt` under `.e2e-out/combined-load/`. Exit status: 0 all passed, 1 a list failed or is undecided, 2 a list did not run, 3 only known failures. A list that is left out, such as `vpnUpload` with `--without=upload`, does not change the exit status; the result names it.

The first line names the list, the board and the length of the walk. Times in the report are minutes:seconds from the start of the walk. Failures, known breaches and notes come next. The report ends with the usability summary, the transfer speeds, the memory per feature, the slowest changes and the result:

```text
WALK  list short, wifi board, 6 min 15 s; times are minutes:seconds from the start of the walk
KNOWN  kf-268: 3 breaches after tfMountCdrom on
       1:17  serviceVideo is 0 for 6 s
       1:18  filesFailed is 1 for 1 s
       1:18  clipboardWrong is 1 for 2 s
       in state video + mqtt + cloud + osServices + hid + osVideo + osTerminal + osFiles + osClipboard + tfMountCdrom
       https://github.com/jetkvm/mini/blob/main/tools/combined_load/KNOWN_FAILURES.md#kf-268
NOTE  9 known-failure entries did not occur in this run: kf-272, kf-268 (3), kf-317 (4), kf-240
USABILITY  2 glitches, 7 s in total
           rule                      glitches  seconds  worst
           framesPerSecond under 20         1        6  0 at 1:18 in state video + mqtt + ...
           freezeMs over 500                1        1  5969 at 1:23 in state video + mqtt + ...
SPEEDS  in KiB per second, over the seconds in which each transfer ran
        transfer                 median  lowest  seconds
        terminalBytesPerSecond      368       0       63
        fileBytesPerSecond          168       0       56
MEMORY  per feature: the peak of its tasks in KiB, and the bytes that they kept after it turned off
        feature     internal   PSRAM  kept
        video           15.0  1546.2     0
        mqtt             4.8    70.5     0
        cloud           10.3   172.7   128
CHANGES  44, slowest: tailscale on 7.7 s, osVideo off 5.3 s, httpsMountDisk on 4.9 s
PASS
```

If no state of the run had a feature of the list, a line after the result names it and the reason, for example `Not tested: tailscale (no key, and the Mini is not in a tailnet)`.

After each list the tool turns every variable off, retrying any failed switch once from a fresh page load. A last line `LEFT ON` names anything still on afterwards.

Re-judge a recording: `node tools/combined_load/runner/judge.mjs <recording.jsonl>`.

## Tests

```sh
node --test tools/combined_load/runner/combined_load.test.mjs
```
