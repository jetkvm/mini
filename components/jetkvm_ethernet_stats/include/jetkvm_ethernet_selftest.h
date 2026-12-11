#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jetkvm_ethernet_stats.h"

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JETKVM_SELFTEST_SIZES 8
#define JETKVM_SELFTEST_SPEEDS 2
#define JETKVM_SELFTEST_BURST 16
#define JETKVM_SELFTEST_HEADER 26
/* Frame length without the FCS; on the wire each frame also takes the FCS,
 * preamble, SFD and the inter-frame gap: 24 bytes. */
#define JETKVM_SELFTEST_WIRE_OVERHEAD 24

extern const uint16_t jetkvm_selftest_sizes[JETKVM_SELFTEST_SIZES];
extern const uint8_t jetkvm_selftest_speeds[JETKVM_SELFTEST_SPEEDS];

typedef enum {
    JETKVM_SELFTEST_NOT_RUN,
    JETKVM_SELFTEST_RUNNING,
    JETKVM_SELFTEST_DONE,
    JETKVM_SELFTEST_FAILED,
} jetkvm_selftest_state_t;

typedef struct {
    uint32_t sent;
    uint32_t intact;
    uint32_t crc_errors;
    uint32_t other_errors;
    uint32_t wrong_content;
    uint32_t missing;
} jetkvm_selftest_count_t;

typedef struct {
    uint32_t samples;
    double ppm;
    double spread_ppm;
    double overhead_bytes;
} jetkvm_selftest_clock_t;

typedef struct {
    jetkvm_selftest_state_t state;
    const char *error;
    uint32_t runs;
    uint32_t finished_uptime_s;
    int32_t ptp_skew_ppm;
    uint32_t other_frames;
    uint32_t attempts[JETKVM_SELFTEST_SPEEDS];
    jetkvm_selftest_count_t counts[JETKVM_SELFTEST_SPEEDS][JETKVM_SELFTEST_SIZES];
    jetkvm_selftest_clock_t clock[JETKVM_SELFTEST_SPEEDS];
    /* Damaged frames built on purpose and sent in loopback at 100 Mbit/s. */
    uint32_t probe_checks;
    uint32_t probe_passes;
    int32_t probe_first_failure;
    /* Transmit counters gained while the MAC ran half duplex in loopback,
     * where its own looped frame collides with the transmission. */
    bool collision_checked;
    uint32_t collision_frames;
    uint32_t collision_errors;
    uint32_t collision_count;
    uint32_t collision_late;
    uint32_t collision_excessive;
} jetkvm_selftest_result_t;

typedef enum {
    JETKVM_SELFTEST_FOREIGN,
    JETKVM_SELFTEST_INTACT,
    JETKVM_SELFTEST_WRONG,
} jetkvm_selftest_kind_t;

void jetkvm_selftest_frame(uint8_t *frame, size_t len, const uint8_t mac[6], uint16_t run, uint32_t seq);
jetkvm_selftest_kind_t jetkvm_selftest_classify(const uint8_t *frame, size_t len, uint16_t run, uint32_t *seq);
/* Mean receive-timestamp spacing of a burst in ns; 0 unless every frame came
 * back with a timestamp and each spacing is back to back. */
double jetkvm_selftest_burst_period(const int64_t *ts_ns, uint32_t mask, size_t count, double nominal_ns);
/* Frame spacing grows by one byte time per byte of frame length, so two
 * lengths give the byte time without an assumption about the gap. */
bool jetkvm_selftest_clock_sample(double period_large_ns, double period_small_ns, size_t large, size_t small,
                                  double nominal_byte_ns, double *ppm, double *overhead_bytes);
void jetkvm_selftest_summarize(const double *ppm, const double *overhead_bytes, size_t count,
                               jetkvm_selftest_clock_t *clock);

void jetkvm_ethernet_selftest_attach(void *eth_handle, void *esp_netif);
/* ESP_ERR_NOT_SUPPORTED without Ethernet, ESP_ERR_INVALID_STATE while a test
 * runs or the link is down. The test starts 1 s later. */
esp_err_t jetkvm_ethernet_selftest_start(int32_t ptp_skew_ppm);
bool jetkvm_ethernet_selftest_running(void);
void jetkvm_ethernet_selftest_snapshot(jetkvm_selftest_result_t *result);
/* Transmit errors that the self-test's collision checks caused, summed over
 * runs, so that the transmit counters can leave them out. */
void jetkvm_ethernet_selftest_transmit_share(jetkvm_ethernet_transmit_t *share);
/* The same for the driver's receive error counts while the test ran; only
 * the error fields are written. */
void jetkvm_ethernet_selftest_receive_share(jetkvm_ethernet_receive_t *share);

#ifdef __cplusplus
}
#endif
