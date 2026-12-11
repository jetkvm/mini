#include "jetkvm_ethernet_probe.h"

#include <stdatomic.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_ETH_USE_ESP32_EMAC
#include "esp_eth_mac_esp.h"
#include "freertos/FreeRTOS.h"
#endif

const uint8_t jetkvm_probe_pattern[JETKVM_PROBE_PATTERN_LENGTH] = {
    0x66, 0xed, 0x7b, 0xaf, 0x3d, 0x5d, 0x88, 0x79, 0x26, 0xb3, 0xf4, 0x85, 0x4d, 0x03, 0x54, 0x47};

#define FCS_LENGTH 4
#define MIN_WINDOW_BITS 128
#define MAX_WINDOW_BITS 512

static uint8_t expected_byte(size_t offset, unsigned phase)
{
    return jetkvm_probe_pattern[(offset - JETKVM_PROBE_PAYLOAD_OFFSET + phase) % JETKVM_PROBE_PATTERN_LENGTH];
}

/* Ethernet sends each byte least significant bit first; bit n of a frame is
 * bit n % 8 of byte n / 8. */
static unsigned frame_bit(const uint8_t *frame, size_t n)
{
    return (frame[n / 8] >> (n % 8)) & 1U;
}

static unsigned expected_bit(size_t n, unsigned phase)
{
    return (expected_byte(n / 8, phase) >> (n % 8)) & 1U;
}

static size_t mismatches(const uint8_t *frame, size_t start, size_t stop, unsigned phase, int shift)
{
    size_t count = 0;
    for (size_t n = start; n < stop; n++) {
        count += frame_bit(frame, n) != expected_bit((size_t)((long)n - shift), phase);
    }
    return count;
}

static bool find_phase(const uint8_t *frame, unsigned *phase)
{
    for (unsigned p = 0; p < JETKVM_PROBE_PATTERN_LENGTH; p++) {
        size_t i = 0;
        while (i < JETKVM_PROBE_PATTERN_LENGTH &&
               frame[JETKVM_PROBE_PAYLOAD_OFFSET + i] == expected_byte(JETKVM_PROBE_PAYLOAD_OFFSET + i, p)) {
            i++;
        }
        if (i == JETKVM_PROBE_PATTERN_LENGTH) {
            *phase = p;
            return true;
        }
    }
    return false;
}

/* A shift fits when at most 1 % of the window's bits disagree. */
static bool best_shift(const uint8_t *frame, size_t start, size_t stop, unsigned phase, int *shift)
{
    size_t best = (size_t)-1;
    for (int k = -JETKVM_PROBE_MAX_SHIFT; k <= JETKVM_PROBE_MAX_SHIFT; k++) {
        if (k == 0) continue;
        const size_t m = mismatches(frame, start, stop, phase, k);
        if (m < best) {
            best = m;
            *shift = k;
        }
    }
    return best * 100 <= stop - start;
}

static uint32_t ipv4_frame_length(const uint8_t *frame)
{
    if (frame[12] != 0x08 || frame[13] != 0x00) return 0;
    return 14U + ((uint32_t)frame[16] << 8 | frame[17]) + FCS_LENGTH;
}

jetkvm_probe_result_t jetkvm_probe_analyze(const uint8_t *frame, size_t length, const uint8_t mac[6])
{
    jetkvm_probe_result_t r = {.kind = JETKVM_PROBE_NOT_PROBE};
    if (length < JETKVM_PROBE_PAYLOAD_OFFSET + JETKVM_PROBE_PATTERN_LENGTH + FCS_LENGTH || memcmp(frame, mac, 6) != 0) {
        return r;
    }
    const size_t end = length - FCS_LENGTH;
    unsigned phase = 0;
    if (!find_phase(frame, &phase)) {
        /* The data moved before the payload: try every phase. */
        const size_t start = (JETKVM_PROBE_PAYLOAD_OFFSET + 1) * 8;
        size_t stop = end * 8;
        if (stop > start + MAX_WINDOW_BITS) stop = start + MAX_WINDOW_BITS;
        if (stop < start + MIN_WINDOW_BITS) return r;
        for (unsigned p = 0; p < JETKVM_PROBE_PATTERN_LENGTH; p++) {
            int shift = 0;
            if (best_shift(frame, start, stop, p, &shift)) {
                r.kind = JETKVM_PROBE_SHIFTED;
                r.first_wrong = JETKVM_PROBE_PAYLOAD_OFFSET;
                r.shift_bits = (int8_t)shift;
                return r;
            }
        }
        return r;
    }
    size_t f = JETKVM_PROBE_PAYLOAD_OFFSET + JETKVM_PROBE_PATTERN_LENGTH;
    while (f < end && frame[f] == expected_byte(f, phase)) f++;
    r.expected_length = ipv4_frame_length(frame);
    if (f == end) {
        r.kind = JETKVM_PROBE_PAYLOAD_INTACT;
        return r;
    }
    r.first_wrong = (uint32_t)f;
    const size_t start = (f + 1) * 8;
    size_t stop = end * 8;
    if (stop > start + MAX_WINDOW_BITS) stop = start + MAX_WINDOW_BITS;
    int shift = 0;
    if (stop < start + MIN_WINDOW_BITS) {
        r.kind = JETKVM_PROBE_TOO_LATE;
    } else if (best_shift(frame, start, stop, phase, &shift)) {
        r.kind = JETKVM_PROBE_SHIFTED;
        r.shift_bits = (int8_t)shift;
    } else {
        r.kind = JETKVM_PROBE_BIT_ERRORS;
        r.wrong_bits = (uint32_t)mismatches(frame, f * 8, end * 8, phase, 0);
    }
    return r;
}

bool jetkvm_probe_is_intact(const uint8_t *frame, size_t length, const uint8_t mac[6])
{
    unsigned phase = 0;
    return length >= JETKVM_PROBE_PAYLOAD_OFFSET + JETKVM_PROBE_PATTERN_LENGTH && memcmp(frame, mac, 6) == 0 &&
           frame[12] == 0x08 && frame[13] == 0x00 && frame[23] == 1 && frame[34] == 8 && find_phase(frame, &phase);
}

void jetkvm_probe_record(jetkvm_probe_stats_t *stats, const jetkvm_probe_result_t *r, size_t length)
{
    static const size_t limits[JETKVM_PROBE_LENGTH_BINS - 1] = {128, 256, 512, 768, 1024};
    const size_t without_fcs = length > FCS_LENGTH ? length - FCS_LENGTH : 0;
    size_t bin = 0;
    while (bin < JETKVM_PROBE_LENGTH_BINS - 1 && without_fcs > limits[bin]) bin++;
    stats->error_lengths[bin]++;
    if (r->kind == JETKVM_PROBE_NOT_PROBE) {
        stats->unrecognized++;
        return;
    }
    stats->damaged++;
    if (r->expected_length == 0) {
        stats->length_delta[10]++;
    } else {
        const long delta = (long)length - (long)r->expected_length;
        stats->length_delta[delta >= -4 && delta <= 4 ? (size_t)(delta + 4) : 9]++;
    }
    if (r->kind != JETKVM_PROBE_PAYLOAD_INTACT) {
        const size_t offset_bin = r->first_wrong / 128;
        stats->first_wrong[offset_bin < JETKVM_PROBE_OFFSET_BINS ? offset_bin : JETKVM_PROBE_OFFSET_BINS - 1]++;
    }
    switch (r->kind) {
    case JETKVM_PROBE_SHIFTED:
        stats->shift[r->shift_bits + JETKVM_PROBE_MAX_SHIFT]++;
        break;
    case JETKVM_PROBE_BIT_ERRORS:
        stats->shift[JETKVM_PROBE_MAX_SHIFT]++;
        stats->wrong_bits[r->wrong_bits <= 1 ? 0 : r->wrong_bits == 2 ? 1 : r->wrong_bits <= 8 ? 2 : 3]++;
        break;
    case JETKVM_PROBE_TOO_LATE:
        stats->too_late++;
        break;
    default:
        stats->payload_intact++;
        break;
    }
    stats->recent[stats->recent_count % JETKVM_PROBE_RECENT] = (jetkvm_probe_record_t){
        .length = (uint32_t)length, .expected_length = r->expected_length, .first_wrong = r->first_wrong,
        .shift_bits = r->shift_bits, .kind = (uint8_t)r->kind};
    stats->recent_count++;
}

static unsigned built_bit(const uint8_t *frame, size_t size, size_t n)
{
    const size_t offset = n / 8;
    const uint8_t byte = offset < size ? frame[offset] : expected_byte(offset, 0);
    return (byte >> (n % 8)) & 1U;
}

static void set_bit(uint8_t *frame, size_t n, unsigned value)
{
    frame[n / 8] = (uint8_t)((frame[n / 8] & ~(1U << (n % 8))) | (value << (n % 8)));
}

size_t jetkvm_probe_build(uint8_t *frame, size_t size, const uint8_t mac[6], size_t at_byte, int shift_bits,
                          size_t flip_bit, size_t drop)
{
    memset(frame, 0, JETKVM_PROBE_PAYLOAD_OFFSET);
    memcpy(frame, mac, 6);
    memcpy(frame + 6, mac, 6);
    frame[12] = 0x08;
    frame[14] = 0x45;
    frame[16] = (uint8_t)((size - 14) >> 8);
    frame[17] = (uint8_t)(size - 14);
    frame[22] = 64;
    frame[23] = 1;
    frame[34] = 8;
    for (size_t o = JETKVM_PROBE_PAYLOAD_OFFSET; o < size; o++) frame[o] = expected_byte(o, 0);
    const size_t first = at_byte * 8, last = size * 8;
    if (shift_bits > 0) {
        for (size_t n = last; n-- > first;) set_bit(frame, n, built_bit(frame, size, n - (size_t)shift_bits));
    } else if (shift_bits < 0) {
        for (size_t n = first; n < last; n++) set_bit(frame, n, built_bit(frame, size, n + (size_t)-shift_bits));
    }
    if (flip_bit != 0) set_bit(frame, flip_bit, !built_bit(frame, size, flip_bit));
    const size_t length = size - drop;
    static const uint8_t wrong_fcs[FCS_LENGTH] = {0xde, 0xad, 0xbe, 0xef};
    memcpy(frame + length, wrong_fcs, FCS_LENGTH);
    return length + FCS_LENGTH;
}

#if CONFIG_ETH_USE_ESP32_EMAC
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static jetkvm_probe_stats_t s_stats, s_capture_stats;
static uint8_t s_mac[6];
static atomic_bool s_capture;

static void damaged_frame(const uint8_t *frame, uint32_t length, uint32_t status)
{
    (void)status;
    const bool capture = atomic_load(&s_capture);
    if (capture && (length < 12 || memcmp(frame + 6, s_mac, 6) != 0)) return;
    const jetkvm_probe_result_t r = jetkvm_probe_analyze(frame, length, s_mac);
    portENTER_CRITICAL(&s_lock);
    jetkvm_probe_record(capture ? &s_capture_stats : &s_stats, &r, length);
    portEXIT_CRITICAL(&s_lock);
}

void jetkvm_ethernet_probe_attach(const uint8_t mac[6])
{
    memcpy(s_mac, mac, 6);
    esp_eth_mac_esp32_set_rx_error_hook(damaged_frame);
}

void jetkvm_ethernet_probe_capture(bool on)
{
    if (on) {
        portENTER_CRITICAL(&s_lock);
        s_capture_stats = (jetkvm_probe_stats_t){0};
        portEXIT_CRITICAL(&s_lock);
    }
    atomic_store(&s_capture, on);
}

void jetkvm_ethernet_probe_count_good(const uint8_t *frame, size_t length)
{
    if (!jetkvm_probe_is_intact(frame, length, s_mac)) return;
    portENTER_CRITICAL(&s_lock);
    s_stats.good++;
    portEXIT_CRITICAL(&s_lock);
}

void jetkvm_ethernet_probe_snapshot(jetkvm_probe_stats_t *stats, bool capture)
{
    portENTER_CRITICAL(&s_lock);
    *stats = capture ? s_capture_stats : s_stats;
    portEXIT_CRITICAL(&s_lock);
}
#else
void jetkvm_ethernet_probe_attach(const uint8_t mac[6])
{
    (void)mac;
}

void jetkvm_ethernet_probe_capture(bool on)
{
    (void)on;
}

void jetkvm_ethernet_probe_count_good(const uint8_t *frame, size_t length)
{
    (void)frame;
    (void)length;
}

void jetkvm_ethernet_probe_snapshot(jetkvm_probe_stats_t *stats, bool capture)
{
    (void)capture;
    *stats = (jetkvm_probe_stats_t){0};
}
#endif
