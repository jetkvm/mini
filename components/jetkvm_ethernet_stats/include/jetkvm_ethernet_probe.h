#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ping -p 66ed7baf3d5d887926b3f4854d035447: no bit shift of this pattern's
 * repetition agrees with it in more than 70 of 128 bits. */
#define JETKVM_PROBE_PATTERN_LENGTH 16
extern const uint8_t jetkvm_probe_pattern[JETKVM_PROBE_PATTERN_LENGTH];

/* Ethernet, IPv4 and ICMP headers and the 16-byte ping timestamp. */
#define JETKVM_PROBE_PAYLOAD_OFFSET 58
#define JETKVM_PROBE_MAX_SHIFT 8
#define JETKVM_PROBE_NO_SHIFT 0
#define JETKVM_PROBE_OFFSET_BINS 12
#define JETKVM_PROBE_LENGTH_BINS 6
#define JETKVM_PROBE_RECENT 8

typedef enum {
    JETKVM_PROBE_NOT_PROBE,
    /* Payload matches; the damage is in the headers or the FCS. */
    JETKVM_PROBE_PAYLOAD_INTACT,
    /* From the first wrong byte on, the data is the expected data moved by
     * shift_bits on the wire: positive means bits were inserted. */
    JETKVM_PROBE_SHIFTED,
    /* Fewer than 16 bytes follow the first wrong byte. */
    JETKVM_PROBE_TOO_LATE,
    /* Wrong bits without a shift. */
    JETKVM_PROBE_BIT_ERRORS,
} jetkvm_probe_kind_t;

typedef struct {
    jetkvm_probe_kind_t kind;
    /* From the IPv4 total length, with FCS; 0 when the header is suspect. */
    uint32_t expected_length;
    uint32_t first_wrong;
    int8_t shift_bits;
    uint32_t wrong_bits;
} jetkvm_probe_result_t;

typedef struct {
    uint32_t length;
    uint32_t expected_length;
    uint32_t first_wrong;
    int8_t shift_bits;
    uint8_t kind;
} jetkvm_probe_record_t;

typedef struct {
    uint32_t good;
    uint32_t damaged;
    uint32_t unrecognized;
    uint32_t error_lengths[JETKVM_PROBE_LENGTH_BINS];
    /* -4 to +4 bytes, then other, then unknown. */
    uint32_t length_delta[11];
    /* 128-byte bins of the first wrong byte. */
    uint32_t first_wrong[JETKVM_PROBE_OFFSET_BINS];
    /* -8 to +8 bits; index 8 counts frames without a shift. */
    uint32_t shift[2 * JETKVM_PROBE_MAX_SHIFT + 1];
    uint32_t too_late;
    uint32_t payload_intact;
    /* 1, 2, 3-8 and more wrong bits, for frames without a shift. */
    uint32_t wrong_bits[4];
    uint32_t recent_count;
    jetkvm_probe_record_t recent[JETKVM_PROBE_RECENT];
} jetkvm_probe_stats_t;

/* frame and length include the FCS, as the EMAC hands an error frame over. */
jetkvm_probe_result_t jetkvm_probe_analyze(const uint8_t *frame, size_t length, const uint8_t mac[6]);
/* An intact echo request of the pattern addressed to mac, without FCS. */
bool jetkvm_probe_is_intact(const uint8_t *frame, size_t length, const uint8_t mac[6]);
void jetkvm_probe_record(jetkvm_probe_stats_t *stats, const jetkvm_probe_result_t *result, size_t length);
/* An echo request of size bytes plus 4 wrong FCS bytes from and to mac, the
 * wire bits from byte at_byte on moved by shift_bits, a bit flipped at
 * flip_bit when it is not 0, and drop bytes cut from the end before the FCS. */
size_t jetkvm_probe_build(uint8_t *frame, size_t size, const uint8_t mac[6], size_t at_byte, int shift_bits,
                          size_t flip_bit, size_t drop);

void jetkvm_ethernet_probe_attach(const uint8_t mac[6]);
/* Damaged frames go to the self-test's own counts while it captures. */
void jetkvm_ethernet_probe_capture(bool on);
void jetkvm_ethernet_probe_count_good(const uint8_t *frame, size_t length);
void jetkvm_ethernet_probe_snapshot(jetkvm_probe_stats_t *stats, bool capture);

#ifdef __cplusplus
}
#endif
