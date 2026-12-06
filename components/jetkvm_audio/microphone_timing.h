#pragma once

#include <stdbool.h>
#include <stdint.h>

#define MICROPHONE_TARGET_START_MS 80U

typedef struct {
    int32_t earliest;
    int32_t latest;
} microphone_lateness_t;

typedef struct {
    bool continuous;
    uint32_t expected_pts;
    microphone_lateness_t window;
    microphone_lateness_t window_before;
    bool have_window_before;
    uint32_t window_started_ms;
} microphone_timing_t;

typedef enum {
    MICROPHONE_PACKET_NEXT,
    MICROPHONE_PACKET_LATE,
    MICROPHONE_PACKET_NEW_START,
} microphone_packet_t;

/* Where the packet with its first sample at `pts` goes. For NEXT,
 * `silence_ms` is the silence that goes before it. */
microphone_packet_t microphone_timing_place(microphone_timing_t *timing,
                                            uint32_t pts,
                                            uint32_t *silence_ms);
/* The packet at `pts` that came at `came_ms` decoded to `duration_ms` of
 * samples. Returns the target level in ms. */
uint32_t microphone_timing_add(microphone_timing_t *timing, uint32_t pts,
                               uint32_t came_ms, uint32_t duration_ms);
