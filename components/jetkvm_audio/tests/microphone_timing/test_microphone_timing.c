#include <assert.h>
#include <stdio.h>

#include "microphone_timing.h"

#define PACKET_MS 20U

typedef struct {
    microphone_timing_t timing;
    uint32_t pts;
    uint32_t came_ms;
    uint32_t target_ms;
} stream_t;

static microphone_packet_t send_at(stream_t *stream, uint32_t pts,
                                   uint32_t came_ms, uint32_t *silence_ms)
{
    const microphone_packet_t placed =
        microphone_timing_place(&stream->timing, pts, silence_ms);
    if (placed != MICROPHONE_PACKET_LATE) {
        stream->target_ms = microphone_timing_add(&stream->timing, pts,
                                                  came_ms, PACKET_MS);
    }
    return placed;
}

static void steady(stream_t *stream, uint32_t packets)
{
    for (uint32_t i = 0; i < packets; ++i) {
        stream->pts += PACKET_MS;
        stream->came_ms += PACKET_MS;
        uint32_t silence_ms = 1;
        assert(send_at(stream, stream->pts, stream->came_ms, &silence_ms) ==
               MICROPHONE_PACKET_NEXT);
        assert(silence_ms == 0);
    }
}

static stream_t start(uint32_t pts, uint32_t came_ms)
{
    stream_t stream = {.pts = pts, .came_ms = came_ms};
    uint32_t silence_ms = 1;
    assert(send_at(&stream, pts, came_ms, &silence_ms) ==
           MICROPHONE_PACKET_NEXT);
    assert(silence_ms == 0);
    return stream;
}

static void test_steady_stream_settles_at_the_minimum(void)
{
    stream_t stream = start(1000, 500000);
    assert(stream.target_ms == MICROPHONE_TARGET_START_MS);
    steady(&stream, 150);
    assert(stream.target_ms == MICROPHONE_TARGET_START_MS);
    steady(&stream, 100);
    assert(stream.target_ms == 40);
}

static void test_late_packets_raise_the_target_for_two_windows(void)
{
    stream_t stream = start(1000, 500000);
    steady(&stream, 250);
    assert(stream.target_ms == 40);

    stream.pts += PACKET_MS;
    stream.came_ms += PACKET_MS;
    uint32_t silence_ms;
    assert(send_at(&stream, stream.pts, stream.came_ms + 60, &silence_ms) ==
           MICROPHONE_PACKET_NEXT);
    assert(stream.target_ms == 60 + 25);
    steady(&stream, 300);
    assert(stream.target_ms == 60 + 25);
    steady(&stream, 200);
    assert(stream.target_ms == 40);

    stream.pts += PACKET_MS;
    stream.came_ms += PACKET_MS;
    assert(send_at(&stream, stream.pts, stream.came_ms + 400, &silence_ms) ==
           MICROPHONE_PACKET_NEXT);
    assert(stream.target_ms == 150);
}

static void test_a_short_gap_is_silence_and_an_old_packet_is_late(void)
{
    stream_t stream = start(1000, 500000);
    uint32_t silence_ms;

    assert(send_at(&stream, stream.pts + PACKET_MS + 40, stream.came_ms + 60,
                   &silence_ms) == MICROPHONE_PACKET_NEXT);
    assert(silence_ms == 40);
    stream.pts += PACKET_MS + 40;
    stream.came_ms += 60;

    assert(send_at(&stream, stream.pts + PACKET_MS + 3, stream.came_ms + 23,
                   &silence_ms) == MICROPHONE_PACKET_NEXT);
    assert(silence_ms == 0);
    stream.pts += PACKET_MS + 3;
    stream.came_ms += 23;

    assert(send_at(&stream, stream.pts + PACKET_MS + 200, stream.came_ms + 220,
                   &silence_ms) == MICROPHONE_PACKET_NEXT);
    assert(silence_ms == 200);
    stream.pts += PACKET_MS + 200;
    stream.came_ms += 220;

    const uint32_t target_ms = stream.target_ms;
    assert(send_at(&stream, stream.pts - PACKET_MS, stream.came_ms + 20,
                   &silence_ms) == MICROPHONE_PACKET_LATE);
    assert(send_at(&stream, stream.pts + PACKET_MS - 200, stream.came_ms + 20,
                   &silence_ms) == MICROPHONE_PACKET_LATE);
    assert(stream.target_ms == target_ms);
    steady(&stream, 1);
}

static void test_a_long_gap_is_a_new_start(int32_t jump_ms)
{
    stream_t stream = start(1000, 500000);
    steady(&stream, 250);
    assert(stream.target_ms == 40);

    stream.pts += PACKET_MS + (uint32_t)jump_ms;
    stream.came_ms += PACKET_MS;
    uint32_t silence_ms = 1;
    assert(send_at(&stream, stream.pts, stream.came_ms, &silence_ms) ==
           MICROPHONE_PACKET_NEW_START);
    assert(silence_ms == 0);
    assert(stream.target_ms == MICROPHONE_TARGET_START_MS);
    steady(&stream, 1);
    assert(stream.target_ms == MICROPHONE_TARGET_START_MS);
}

static void test_times_wrap(void)
{
    stream_t stream = start(UINT32_MAX - 50, UINT32_MAX - 30);
    steady(&stream, 10);
    assert(stream.target_ms == MICROPHONE_TARGET_START_MS);

    uint32_t silence_ms;
    stream = start(UINT32_MAX - 10, 1000);
    assert(send_at(&stream, stream.pts + PACKET_MS + 40, stream.came_ms + 60,
                   &silence_ms) == MICROPHONE_PACKET_NEXT);
    assert(silence_ms == 40);
    assert(stream.target_ms == MICROPHONE_TARGET_START_MS);
}

int main(void)
{
    test_steady_stream_settles_at_the_minimum();
    test_late_packets_raise_the_target_for_two_windows();
    test_a_short_gap_is_silence_and_an_old_packet_is_late();
    test_a_long_gap_is_a_new_start(201);
    test_a_long_gap_is_a_new_start(-201 - (int32_t)PACKET_MS);
    test_a_long_gap_is_a_new_start(INT32_MIN);
    test_times_wrap();
    printf("jetkvm_audio microphone timing: PASS\n");
    return 0;
}
