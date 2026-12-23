#!/usr/bin/env python3
from pathlib import Path
import re
import subprocess
import tempfile

COMPONENT = Path(__file__).resolve().parents[1]
TRANSPORT = (COMPONENT / "webrtc_transport.c").read_text()
PEER = (COMPONENT.parents[1] / "third_party/esp_peer/src/core/peer_default.c").read_text()


def function(source, signature):
    start = source.index(signature)
    pos = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[start:pos] + "\n"


defines = "\n".join(re.findall(r"^#define SEND_TURN_\w+ .*$", TRANSPORT, re.M)) + "\n"

PREAMBLE = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define LOCAL static
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
enum { ESP_PEER_ERR_NONE = 0, ESP_PEER_ERR_INVALID_ARG = -1, ESP_PEER_ERR_WRONG_STATE = -6 };
enum { ESP_PEER_STATE_DISCONNECTED = 1, ESP_PEER_STATE_CONNECTED = 7 };
enum { ESP_PEER_MEDIA_DIR_SEND_ONLY = 1, PEER_MEDIA_VIDEO = 1, PEER_FMT_N = 5 };

typedef struct { uint32_t pts; uint8_t *data; int size; } esp_peer_video_frame_t;
typedef struct { uint8_t fmt_idx; } peer_codec_desc_t;
typedef struct { int unused; } rtp_encoder_t;
typedef struct {
    int state;
    bool b_remote_sdp_got;
    uint8_t codec_fmt_id[PEER_FMT_N];
    struct { int video_dir; struct { int codec; } video_info; } cfg;
    rtp_encoder_t vrtp_encoder;
} peer_t;
typedef peer_t *esp_peer_handle_t;
static const peer_codec_desc_t *peer_find_codec(int media, int codec)
{
    static const peer_codec_desc_t h264 = {.fmt_idx = 3};
    (void)media; (void)codec;
    return &h264;
}
static bool peer_fmt_ok(uint8_t v) { return v < 128; }

typedef struct {
    int lock;
    bool peer_connected, sending_video, service_video;
    peer_t *peer;
    int64_t send_turn_since_us, send_turn_receive_us, send_turn_keyboard_us;
} transport_ctx_t;
static peer_t peer;
static transport_ctx_t s_ctx;
static atomic_bool s_datagram_waits;

enum { PACKET_US = 450, POLL_US = 110 };
static int datagram_us;
static int64_t now_us;
static int packets, frame_packets, receives, reports, sounds, kept, nested;
static int waiting, disconnect_at, stop_at, unsent_from;
static uint32_t slice_budget, slice_used;
static bool slice_emptied;
static int64_t esp_timer_get_time(void) { return now_us; }
static bool service_video_locked(const transport_ctx_t *ctx) { return ctx->service_video; }

static int write_rtp_packet(uint8_t *data, size_t size, void *user_data, bool is_audio)
{
    assert(data && size && user_data == &peer && !is_audio);
    assert(peer.state == ESP_PEER_STATE_CONNECTED && s_ctx.sending_video && !nested);
    now_us += PACKET_US;
    ++packets;
    ++kept;
    return unsent_from && packets >= unsent_from ? -200 : (int)size;
}
static void webrtc_peer_udp_rx_slice_begin(bool bounded, uint32_t attempts)
{
    assert(bounded && attempts > 0 && !slice_budget);
    slice_budget = attempts;
    slice_used = 0;
}
static bool webrtc_peer_udp_rx_slice_end(uint32_t *attempts_left)
{
    *attempts_left = 0;
    slice_budget = 0;
    return !slice_emptied;
}
static bool webrtc_peer_udp_rx_emptied(void) { return slice_emptied; }
static int esp_peer_main_loop(peer_t *pc)
{
    /* The packet before the turn is stored, and only one turn runs. */
    assert(pc == &peer && kept == packets && !nested && !s_ctx.sending_video);
    assert(pc->state == ESP_PEER_STATE_CONNECTED && slice_budget);
    ++nested;
    ++receives;
    if (disconnect_at && receives == disconnect_at) {
        pc->state = ESP_PEER_STATE_DISCONNECTED;
        s_ctx.peer_connected = false;
    }
    for (;;) {
        if (slice_used == slice_budget) break;
        ++slice_used;
        now_us += POLL_US;
        slice_emptied = !waiting;
        if (!waiting) break;
        --waiting;
        now_us += datagram_us;
        /* esp_peer ends the receive at a packet that fails its checks. */
        if (receives == stop_at) break;
    }
    --nested;
    return 0;
}
static int64_t publish_keyboard_change(transport_ctx_t *ctx)
{
    assert(ctx == &s_ctx && !ctx->sending_video);
    ++reports;
    now_us += 20;
    return 20;
}
static void send_pending_audio(transport_ctx_t *ctx)
{
    assert(ctx == &s_ctx && !ctx->sending_video);
    ++sounds;
}
void esp_peer_video_packet_sent(void);
static void write_rtp_vid_packet(uint8_t *data, size_t size, void *user_data);
static int rtp_encoder_encode(rtp_encoder_t *encoder, uint32_t pts, uint8_t *data, size_t size)
{
    (void)encoder; (void)pts;
    for (int i = 0; i < frame_packets; ++i) write_rtp_vid_packet(data, size, &peer);
    return 0;
}
"""

CHECKS = r"""
static void reset(int count)
{
    peer = (peer_t){.state = ESP_PEER_STATE_CONNECTED,
                    .cfg = {.video_dir = ESP_PEER_MEDIA_DIR_SEND_ONLY}};
    s_ctx = (transport_ctx_t){.peer = &peer, .peer_connected = true};
    atomic_store(&s_datagram_waits, false);
    now_us = 1000000;
    s_ctx.send_turn_since_us = now_us;
    packets = receives = reports = sounds = kept = waiting = 0;
    disconnect_at = stop_at = unsent_from = datagram_us = 0;
    frame_packets = count;
}
static int send_frame(void)
{
    uint8_t data[4] = {0};
    esp_peer_video_frame_t frame = {.data = data, .size = sizeof(data)};
    s_ctx.sending_video = true;
    const int ret = peer_send_video(&peer, &frame);
    assert(s_ctx.sending_video);
    s_ctx.sending_video = false;
    return ret;
}
int main(void)
{
    /* Without a datagram the turns do not read the socket. The seventh
     * packet is the first that ends 3 ms after the frame's start or the
     * last turn. */
    reset(100);
    assert(send_frame() == ESP_PEER_ERR_NONE && packets == 100);
    assert(receives == 0 && s_ctx.send_turn_receive_us == 0);
    assert(sounds == 14 && reports == 14 && s_ctx.send_turn_keyboard_us == 14 * 20);

    /* A frame of less than 3 ms has no turn. */
    reset(6);
    assert(send_frame() == ESP_PEER_ERR_NONE && packets == 6 && sounds == 0);

    /* One datagram costs one receive: its second attempt finds nothing. */
    reset(100);
    waiting = 1;
    atomic_store(&s_datagram_waits, true);
    assert(send_frame() == ESP_PEER_ERR_NONE);
    assert(receives == 1 && waiting == 0 && !atomic_load(&s_datagram_waits));
    assert(s_ctx.send_turn_receive_us == 2 * POLL_US);

    reset(100);
    waiting = 5;
    atomic_store(&s_datagram_waits, true);
    assert(send_frame() == ESP_PEER_ERR_NONE);
    assert(receives == 3 && waiting == 0 && !atomic_load(&s_datagram_waits));

    /* A file transfer keeps the socket full, at 2.5 ms per datagram: the
     * packets of the frame still get more than half of the time. */
    reset(100);
    waiting = 1000;
    datagram_us = 2500;
    atomic_store(&s_datagram_waits, true);
    assert(send_frame() == ESP_PEER_ERR_NONE && receives > 4);
    assert(s_ctx.send_turn_receive_us < 100 * PACKET_US);

    /* The first receive ends at a bad packet with one behind it. */
    reset(100);
    waiting = 2;
    stop_at = 1;
    atomic_store(&s_datagram_waits, true);
    assert(send_frame() == ESP_PEER_ERR_NONE);
    assert(receives == 2 && waiting == 0 && !atomic_load(&s_datagram_waits));

    /* The transmit queue takes nothing from packet 20 on: each packet waits
     * for it, and a turn would let the sound and the replies wait as well. */
    reset(100);
    unsent_from = 20;
    assert(send_frame() == ESP_PEER_ERR_NONE && packets == 100 && sounds == 2);

    /* Service video sends its sound and reports, and reads nothing. The
     * datagram stays known for the next frame. */
    reset(100);
    s_ctx.service_video = true;
    waiting = 1;
    atomic_store(&s_datagram_waits, true);
    assert(send_frame() == ESP_PEER_ERR_NONE);
    assert(receives == 0 && sounds == 14 && atomic_load(&s_datagram_waits));

    /* The peer disconnects in the second receive: that turn sends no report
     * and no sound, the rest of the frame is not sent, no turn follows, and
     * the frame counts as failed. */
    reset(100);
    waiting = 50;
    disconnect_at = 2;
    atomic_store(&s_datagram_waits, true);
    assert(send_frame() == ESP_PEER_ERR_WRONG_STATE);
    assert(packets == 15 && receives == 2 && reports == 1 && sounds == 1);
    assert(send_frame() == ESP_PEER_ERR_WRONG_STATE && packets == 15);

    reset(100);
    s_ctx.peer_connected = false;
    atomic_store(&s_datagram_waits, true);
    assert(send_frame() == ESP_PEER_ERR_NONE && packets == 100);
    assert(receives == 0 && sounds == 0 && reports == 0);
    puts("turns within a video send: interval, bounded receive, sound, full queue, service video, disconnect: OK");
}
"""

production = (
    function(PEER, "LOCAL int peer_send_video(") +
    function(PEER, "LOCAL void write_rtp_vid_packet(") +
    defines + function(TRANSPORT, "void esp_peer_video_packet_sent(void)")
)
with tempfile.TemporaryDirectory(prefix="webrtc-send-turns-") as directory:
    temp = Path(directory)
    (temp / "test.c").write_text(PREAMBLE + production + CHECKS)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined",
                    str(temp / "test.c"), "-o", str(temp / "test")], check=True)
    subprocess.run([str(temp / "test")], check=True)
