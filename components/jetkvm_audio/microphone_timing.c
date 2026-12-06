#include "microphone_timing.h"

/* Packets come late in groups. On the Wi-Fi board each video keyframe, one
 * a second, holds the packets behind it for up to 55 ms; on a quiet wired
 * network they come within a few ms. The target is the spread of the
 * packets' lateness over the last one to two windows, plus a margin. Until
 * the first window is complete the target is not under its start value, so
 * a new stream does not run empty at the first keyframe. */
#define LATENESS_WINDOW_MS 4000
#define TARGET_MARGIN_MS 25U
#define TARGET_MIN_MS 40U
#define TARGET_MAX_MS 150U

/* A gap of at most this between the packets' times is lost packets, and
 * silence takes their place. A packet that is at most this much older than
 * the last one is late, and is dropped. A larger difference in either
 * direction is a new start: a new session starts its times at a random
 * value. The times are whole milliseconds, so a gap under the shortest usual
 * packet (10 ms) is rounding. */
#define CONCEAL_MAX_MS 200
#define CONCEAL_MIN_MS 5

microphone_packet_t microphone_timing_place(microphone_timing_t *timing,
                                            uint32_t pts,
                                            uint32_t *silence_ms)
{
    *silence_ms = 0;
    if (!timing->continuous) {
        return MICROPHONE_PACKET_NEXT;
    }
    const int32_t gap_ms = (int32_t)(pts - timing->expected_pts);
    if (gap_ms > CONCEAL_MAX_MS || gap_ms < -CONCEAL_MAX_MS) {
        timing->continuous = false;
        return MICROPHONE_PACKET_NEW_START;
    }
    if (gap_ms < 0) {
        return MICROPHONE_PACKET_LATE;
    }
    if (gap_ms >= CONCEAL_MIN_MS) {
        *silence_ms = (uint32_t)gap_ms;
    }
    return MICROPHONE_PACKET_NEXT;
}

uint32_t microphone_timing_add(microphone_timing_t *timing, uint32_t pts,
                               uint32_t came_ms, uint32_t duration_ms)
{
    timing->expected_pts = pts + duration_ms;
    /* The two clocks have different starts, so only the differences between
     * the packets' values mean something. */
    const int32_t lateness = (int32_t)(came_ms - pts);
    if (!timing->continuous) {
        timing->window = (microphone_lateness_t) {lateness, lateness};
        timing->have_window_before = false;
        timing->window_started_ms = came_ms;
    } else if (came_ms - timing->window_started_ms >= LATENESS_WINDOW_MS) {
        timing->window_before = timing->window;
        timing->have_window_before = true;
        timing->window = (microphone_lateness_t) {lateness, lateness};
        timing->window_started_ms = came_ms;
    } else if (lateness < timing->window.earliest) {
        timing->window.earliest = lateness;
    } else if (lateness > timing->window.latest) {
        timing->window.latest = lateness;
    }
    timing->continuous = true;
    microphone_lateness_t all = timing->window;
    if (timing->have_window_before) {
        if (timing->window_before.earliest < all.earliest) {
            all.earliest = timing->window_before.earliest;
        }
        if (timing->window_before.latest > all.latest) {
            all.latest = timing->window_before.latest;
        }
    }
    uint32_t target = (uint32_t)(all.latest - all.earliest) + TARGET_MARGIN_MS;
    if (target < TARGET_MIN_MS) {
        target = TARGET_MIN_MS;
    }
    if (!timing->have_window_before && target < MICROPHONE_TARGET_START_MS) {
        target = MICROPHONE_TARGET_START_MS;
    }
    if (target > TARGET_MAX_MS) {
        target = TARGET_MAX_MS;
    }
    return target;
}
