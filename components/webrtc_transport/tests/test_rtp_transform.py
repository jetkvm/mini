#!/usr/bin/env python3
"""Audio RTP must not claim the video SSRC or its peer generation."""

from pathlib import Path
import subprocess
import tempfile


COMPONENT = Path(__file__).resolve().parents[1]
PEER_INCLUDE = COMPONENT.parents[1] / "third_party/esp_peer/include"
source = (COMPONENT / "webrtc_transport.c").read_text()
start = source.index("static int rtp_transform(")
end = source.index("{", start) + 1
depth = 1
while depth:
    depth += (source[end] == "{") - (source[end] == "}")
    end += 1

PREAMBLE = r"""
#include <assert.h>
#include <stdio.h>
#include "esp_peer_types.h"
#include "playout_delay.h"

#define RTP_HEADER_MIN_SIZE 12
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static int64_t esp_timer_get_time(void) { return 1; }
static void webrtc_network_timing_set_video_ssrc(uint32_t ssrc) { (void)ssrc; }

typedef struct {
    bool active;
    uint32_t expected_rtp_timestamp;
    int64_t first_rtp_us, marker_us;
} active_send_trace_t;

typedef struct {
    int lock;
    bool sending_video;
    uint32_t active_peer_generation, video_ssrc, video_ssrc_generation;
    uint32_t retransmit_ssrc, retransmit_generation;
    bool active_playout_delay_requested, active_playout_delay_offered;
    bool active_playout_delay_negotiated;
    uint32_t active_playout_delay_generation;
    uint8_t active_playout_delay_extension_id;
    active_send_trace_t active_send_trace;
    struct {
        uint64_t rtp_packets_sent, rtp_bytes_sent, rtp_marker_packets;
        uint64_t rtp_playout_delay_transform_errors, rtp_playout_delay_bytes_added;
        uint64_t rtp_playout_delay_packets_stamped, rtp_playout_delay_packets_bypassed;
        uint32_t last_rtp_timestamp_90khz;
    } stats;
} transport_ctx_t;
"""

CHECKS = r"""
int main(void)
{
    uint8_t video[] = {0x80, 96, 0, 1, 0, 0, 0, 1, 0x12, 0x34, 0x56, 0x78, 0x65};
    uint8_t audio[] = {0x80, 111, 0, 1, 0, 0, 0, 1, 0xab, 0xcd, 0xef, 0x01, 0xf8};
    transport_ctx_t ctx = {.active_peer_generation = 7, .sending_video = true};
    esp_peer_rtp_frame_t frame = {.orig_data = video, .orig_size = sizeof(video)};
    assert(rtp_transform(&frame, &ctx) == ESP_PEER_ERR_NONE);
    assert(ctx.video_ssrc == 0x12345678 && ctx.video_ssrc_generation == 7);

    ctx.sending_video = false;
    frame = (esp_peer_rtp_frame_t){.orig_data = audio, .orig_size = sizeof(audio)};
    assert(rtp_transform(&frame, &ctx) == ESP_PEER_ERR_NONE);
    assert(ctx.video_ssrc == 0x12345678 && ctx.video_ssrc_generation == 7);

    ctx.active_peer_generation = 8;
    assert(rtp_transform(&frame, &ctx) == ESP_PEER_ERR_NONE);
    assert(ctx.video_ssrc == 0x12345678 && ctx.video_ssrc_generation == 7);

    ctx.sending_video = true;
    frame = (esp_peer_rtp_frame_t){.orig_data = video, .orig_size = sizeof(video)};
    assert(rtp_transform(&frame, &ctx) == ESP_PEER_ERR_NONE);
    assert(ctx.video_ssrc == 0x12345678 && ctx.video_ssrc_generation == 8);

    transport_ctx_t cold = {.active_peer_generation = 1};
    frame = (esp_peer_rtp_frame_t){.orig_data = audio, .orig_size = sizeof(audio)};
    assert(rtp_transform(&frame, &cold) == ESP_PEER_ERR_NONE);
    assert(cold.video_ssrc == 0 && cold.video_ssrc_generation == 0);
    puts("audio preserves the video SSRC and peer generation: PASS");
}
"""

with tempfile.TemporaryDirectory(prefix="webrtc-rtp-transform-") as directory:
    temp = Path(directory)
    (temp / "test.c").write_text(PREAMBLE + source[start:end] + CHECKS)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-I", str(COMPONENT), "-I", str(PEER_INCLUDE),
                    str(temp / "test.c"), str(COMPONENT / "playout_delay.c"),
                    "-o", str(temp / "test")], check=True)
    subprocess.run([str(temp / "test")], check=True)
