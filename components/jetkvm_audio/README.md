# Mini USB audio

This component exposes an optional USB Audio Class 2 speaker to the host and streams its sound to the browser as mono Opus. The host sends 48 kHz stereo 16-bit PCM. The same USB audio function can also have a microphone stream: the browser's Opus packets, decoded to 48 kHz mono 16-bit PCM, go to the host. There is no HDMI audio.

`getAudioConfig` and `setAudioConfig` follow the upstream JetKVM UI contract and store the preference in NVS. The USB audio class is a separate USB setting, on by default. Audio flows only when the class is active, the preference is on, the host is streaming, and a peer is connected. `jetkvm_usb_hid` drives `jetkvm_audio_prepare_usb()` and the USB state calls; `webrtc_transport` pulls packets with `jetkvm_audio_pop()` and reports counters in `/webrtc/stats`.

A worker averages each 20 ms stereo frame to mono and encodes it at 64 kbit/s. The USB function stays stereo, so one-channel sound arrives at half amplitude. The SDP `rtpmap` stays `opus/48000/2`, as RFC 7587 requires. The packet queue drops its oldest packet when full. USB, preference, peer, or video-hold changes flush it.

## Constraints

- The worker runs on CPU0 above HTTP and below TCP/IP, because the USB FIFO holds only about 42 ms. CPU1 belongs to the H.264 encoder.
- The codec, buffers, and 64 KiB worker stack are allocated once in PSRAM and never freed. If allocation fails, USB enumerates without audio.
- Preference writes release the mutex during the NVS commit so flash writes cannot block FIFO reads.
- The speaker's endpoint is synchronous, with no feedback endpoint and no hardware volume or mute.

## Microphone

`jetkvm_microphone.c` takes the browser's Opus packets from `webrtc_transport` with `jetkvm_microphone_push()`. A decoder task puts the samples in a ring, and the USB interrupt takes them from it.

- The IN endpoint is asynchronous and has the speaker's endpoint number. The device sets the pace with the number of samples in each USB packet, one more or less than the nominal 6 (high speed) or 48 (full speed), because the browser's sample clock is not the host's.
- The level in the ring is held at a target that follows the spread of the packets' lateness over the last 4 to 8 seconds (`microphone_timing.c`). A gap of up to 200 ms between the packets' times becomes silence; a larger one starts the stream again.
- The decoder task runs on CPU0 at priority 6, the same as the speaker's encoder.
- The decoder, the buffers, and the 64 KiB task stack are allocated in PSRAM when the microphone is first on, and never freed. If allocation fails, USB enumerates without the microphone.

The encoder and decoder are pinned to [esp_audio_codec 2.6.2](https://components.espressif.com/components/espressif/esp_audio_codec/versions/2.6.2).
