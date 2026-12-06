#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* The microphone stream of the USB audio function: Opus packets from the
 * browser, decoded to 48 kHz mono, go to the host. */

/* Allocate the decoder and start the task. USB ownership serializes prepare
 * and ready. */
esp_err_t jetkvm_microphone_prepare_usb(void);
/* `stream_interface` is the microphone's audio streaming interface. */
void jetkvm_microphone_usb_ready(bool ready, uint8_t stream_interface);
/* The host selected an alternate setting of an audio streaming interface.
 * Returns false when the interface is not the microphone's. */
bool jetkvm_microphone_set_interface(uint8_t stream_interface, bool streaming);
void jetkvm_microphone_stream_stopped(void);

/* One Opus packet from the browser, with the time of its first sample in
 * the browser's stream. One caller at a time. */
void jetkvm_microphone_push(const uint8_t *packet, size_t size,
                            uint32_t pts_ms);

typedef struct {
    bool usb_ready;
    /* The host records from the microphone. */
    bool listening;
    /* Samples from the browser go to the host, not silence. */
    bool playing;
    uint32_t received_packets;
    /* Packets that came faster than the decoder took them. */
    uint32_t dropped_packets;
    uint32_t decode_errors;
    /* Samples of silence in the place of packets that did not come. */
    uint32_t concealed_samples;
    /* Times the host needed samples and none were left. */
    uint32_t underruns;
    /* Samples dropped because more than the limit waited for the host. */
    uint32_t skipped_samples;
    /* The mean number of samples that waited for the host, over the last
     * second. */
    uint32_t queued_samples;
    /* The pace of the USB stream against the nominal 48 kHz, in parts per
     * million. */
    int32_t pace_ppm;
} jetkvm_microphone_stats_t;
void jetkvm_microphone_get_stats(jetkvm_microphone_stats_t *stats);
