/* Diagnostic record of TC358743 bridge faults, for the "hdmi-bridge-diag",
 * "hdmi-bridge-polls" and "hdmi-bridge-fault-<n>" lines of the video
 * debugging information.
 *
 * Each fault keeps: the line levels of SDA, SCL and RESETN right after the
 * failed access; whether the chip answers again within
 * HDMI_BRIDGE_DIAG_WINDOW_US without a reset, and with its setup or its
 * reset values; and the result of each reset after that. The periodic polls
 * count apart with and without a running capture.
 *
 * No clock and no lock of its own: the caller gives the time and holds its
 * lock. hdmi_bridge_diag_observe() takes no lock and must run outside it. */
#pragma once

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define HDMI_BRIDGE_DIAG_RECORDS 8
#define HDMI_BRIDGE_DIAG_RESETS 6
#define HDMI_BRIDGE_DIAG_WINDOW_US (INT64_C(3000) * 1000)
#define HDMI_BRIDGE_DIAG_PROBE_GAP_MS 100

typedef enum {
    HDMI_BRIDGE_DIAG_WINDOW_PENDING,
    HDMI_BRIDGE_DIAG_WINDOW_ANSWERED,
    HDMI_BRIDGE_DIAG_WINDOW_SILENT,
} hdmi_bridge_diag_window_state_t;

typedef enum {
    HDMI_BRIDGE_DIAG_RESET_NO_ANSWER,
    HDMI_BRIDGE_DIAG_RESET_SETUP_FAILED,
    HDMI_BRIDGE_DIAG_RESET_OK,
} hdmi_bridge_diag_reset_t;

typedef enum {
    HDMI_BRIDGE_DIAG_AT_ONCE_KEPT,
    HDMI_BRIDGE_DIAG_AT_ONCE_LOST,
    HDMI_BRIDGE_DIAG_LATER_KEPT,
    HDMI_BRIDGE_DIAG_LATER_LOST,
    HDMI_BRIDGE_DIAG_SILENT,
    HDMI_BRIDGE_DIAG_CLASSES,
} hdmi_bridge_diag_class_t;

typedef struct {
    hdmi_bridge_diag_window_state_t state;
    /* From the fault to the first answer. */
    int64_t answer_ms;
    uint32_t failed_probes;
    uint16_t chipid;
    uint16_t fifoctl;
    bool setup_kept;
} hdmi_bridge_diag_window_t;

typedef struct {
    uint32_t number;
    int64_t fault_us;
    /* String literals; the record keeps the pointers. */
    const char *reason;
    const char *error;
    bool video;
    bool temp_valid;
    int32_t temp_decicelsius;
    uint8_t sda;
    uint8_t scl;
    uint8_t resetn;
    hdmi_bridge_diag_window_t window;
    uint32_t resets;
    uint32_t up_after_resets;
    uint8_t reset_results[HDMI_BRIDGE_DIAG_RESETS];
} hdmi_bridge_diag_fault_t;

typedef struct {
    hdmi_bridge_diag_fault_t records[HDMI_BRIDGE_DIAG_RECORDS];
    uint32_t faults;
    uint32_t classes[HDMI_BRIDGE_DIAG_CLASSES];
    /* [0] without a running capture, [1] with one. */
    uint64_t polls[2];
    uint64_t poll_failures[2];
    bool temp_valid;
    int32_t temp_decicelsius;
} hdmi_bridge_diag_t;

typedef struct {
    bool video;
    uint8_t sda;
    uint8_t scl;
    uint8_t resetn;
    bool temp_valid;
    int32_t temp_decicelsius;
} hdmi_bridge_diag_sample_t;

static inline hdmi_bridge_diag_fault_t *
hdmi_bridge_diag_newest(hdmi_bridge_diag_t *diag)
{
    if (diag->faults == 0) {
        return NULL;
    }
    return &diag->records[(diag->faults - 1) % HDMI_BRIDGE_DIAG_RECORDS];
}

static inline void hdmi_bridge_diag_fault(hdmi_bridge_diag_t *diag,
                                          int64_t now_us, const char *reason,
                                          const char *error,
                                          const hdmi_bridge_diag_sample_t *at)
{
    diag->faults++;
    hdmi_bridge_diag_fault_t *record = hdmi_bridge_diag_newest(diag);
    *record = (hdmi_bridge_diag_fault_t) {
        .number = diag->faults,
        .fault_us = now_us,
        .reason = reason,
        .error = error,
        .video = at->video,
        .temp_valid = at->temp_valid,
        .temp_decicelsius = at->temp_decicelsius,
        .sda = at->sda,
        .scl = at->scl,
        .resetn = at->resetn,
    };
}

static inline bool hdmi_bridge_diag_window_pending(hdmi_bridge_diag_t *diag)
{
    const hdmi_bridge_diag_fault_t *record = hdmi_bridge_diag_newest(diag);
    return record != NULL &&
           record->window.state == HDMI_BRIDGE_DIAG_WINDOW_PENDING;
}

static inline void hdmi_bridge_diag_window_done(
    hdmi_bridge_diag_t *diag, const hdmi_bridge_diag_window_t *window)
{
    hdmi_bridge_diag_fault_t *record = hdmi_bridge_diag_newest(diag);
    if (record == NULL ||
        record->window.state != HDMI_BRIDGE_DIAG_WINDOW_PENDING) {
        return;
    }
    record->window = *window;
    hdmi_bridge_diag_class_t class_ = HDMI_BRIDGE_DIAG_SILENT;
    if (window->state == HDMI_BRIDGE_DIAG_WINDOW_ANSWERED) {
        if (window->failed_probes == 0) {
            class_ = window->setup_kept ? HDMI_BRIDGE_DIAG_AT_ONCE_KEPT :
                                          HDMI_BRIDGE_DIAG_AT_ONCE_LOST;
        } else {
            class_ = window->setup_kept ? HDMI_BRIDGE_DIAG_LATER_KEPT :
                                          HDMI_BRIDGE_DIAG_LATER_LOST;
        }
    }
    diag->classes[class_]++;
}

static inline void hdmi_bridge_diag_reset(hdmi_bridge_diag_t *diag,
                                          hdmi_bridge_diag_reset_t result)
{
    hdmi_bridge_diag_fault_t *record = hdmi_bridge_diag_newest(diag);
    if (record == NULL || record->up_after_resets != 0) {
        return;
    }
    if (record->resets < HDMI_BRIDGE_DIAG_RESETS) {
        record->reset_results[record->resets] = (uint8_t)result;
    }
    record->resets++;
    if (result == HDMI_BRIDGE_DIAG_RESET_OK) {
        record->up_after_resets = record->resets;
    }
}

static inline void hdmi_bridge_diag_poll(hdmi_bridge_diag_t *diag, bool video,
                                         bool answered)
{
    diag->polls[video]++;
    diag->poll_failures[video] += !answered;
}

typedef bool (*hdmi_bridge_diag_probe_fn)(void *arg, uint16_t *chipid,
                                          uint16_t *fifoctl, bool *setup_kept);
typedef int64_t (*hdmi_bridge_diag_now_fn)(void *arg);
typedef void (*hdmi_bridge_diag_sleep_fn)(void *arg, uint32_t ms);

/* Probes the chip until it answers, at most until fault_us +
 * HDMI_BRIDGE_DIAG_WINDOW_US, and never touches RESETN. */
static inline hdmi_bridge_diag_window_t hdmi_bridge_diag_observe(
    int64_t fault_us, hdmi_bridge_diag_probe_fn probe,
    hdmi_bridge_diag_now_fn now, hdmi_bridge_diag_sleep_fn sleep, void *arg)
{
    hdmi_bridge_diag_window_t window = {
        .state = HDMI_BRIDGE_DIAG_WINDOW_SILENT,
    };
    for (;;) {
        const int64_t probe_us = now(arg);
        if (probe(arg, &window.chipid, &window.fifoctl, &window.setup_kept)) {
            window.state = HDMI_BRIDGE_DIAG_WINDOW_ANSWERED;
            window.answer_ms = (probe_us - fault_us) / 1000;
            return window;
        }
        window.failed_probes++;
        if (now(arg) - fault_us >= HDMI_BRIDGE_DIAG_WINDOW_US) {
            return window;
        }
        sleep(arg, HDMI_BRIDGE_DIAG_PROBE_GAP_MS);
    }
}

static inline int hdmi_bridge_diag_temp(char *out, size_t cap, bool valid,
                                        int32_t decicelsius)
{
    if (!valid) {
        return snprintf(out, cap, "none");
    }
    const int32_t magnitude = decicelsius < 0 ? -decicelsius : decicelsius;
    return snprintf(out, cap, "%s%" PRId32 ".%" PRId32,
                    decicelsius < 0 ? "-" : "", magnitude / 10,
                    magnitude % 10);
}

static inline const char *hdmi_bridge_diag_reset_name(uint8_t result)
{
    return result == HDMI_BRIDGE_DIAG_RESET_OK ? "ok" :
           result == HDMI_BRIDGE_DIAG_RESET_SETUP_FAILED ? "setup-failed" :
           "no-answer";
}

#define HDMI_BRIDGE_DIAG_APPEND(...)                                    \
    do {                                                                \
        const int n_ = snprintf(out + used, cap - used, __VA_ARGS__);   \
        if (n_ < 0 || (size_t)n_ >= cap - used) {                       \
            return -1;                                                  \
        }                                                               \
        used += (size_t)n_;                                             \
    } while (0)

static inline int hdmi_bridge_diag_format_fault(
    char *out, size_t cap, const hdmi_bridge_diag_fault_t *record,
    int64_t now_us)
{
    size_t used = 0;
    char temp[16];
    hdmi_bridge_diag_temp(temp, sizeof(temp), record->temp_valid,
                          record->temp_decicelsius);
    HDMI_BRIDGE_DIAG_APPEND(
        "\nhdmi-bridge-fault-%" PRIu32 ": uptime-s=%" PRId64
        " age-s=%" PRId64 " reason=\"%s\" error=%s video=%s temp-c=%s"
        " sda=%u scl=%u resetn=%u",
        record->number, record->fault_us / 1000000,
        (now_us - record->fault_us) / 1000000, record->reason, record->error,
        record->video ? "on" : "off", temp, record->sda, record->scl,
        record->resetn);
    const hdmi_bridge_diag_window_t *window = &record->window;
    if (window->state == HDMI_BRIDGE_DIAG_WINDOW_PENDING) {
        HDMI_BRIDGE_DIAG_APPEND(" before-reset=pending");
    } else if (window->state == HDMI_BRIDGE_DIAG_WINDOW_SILENT) {
        HDMI_BRIDGE_DIAG_APPEND(" before-reset=silent-%" PRId64 "ms",
                                HDMI_BRIDGE_DIAG_WINDOW_US / 1000);
    } else {
        HDMI_BRIDGE_DIAG_APPEND(
            " before-reset=answered-%" PRId64 "ms chipid=0x%04x"
            " fifoctl=0x%04x setup=%s",
            window->answer_ms, window->chipid, window->fifoctl,
            window->setup_kept ? "kept" : "lost");
    }
    if (record->resets == 0) {
        HDMI_BRIDGE_DIAG_APPEND(" after-reset=pending");
        return (int)used;
    }
    HDMI_BRIDGE_DIAG_APPEND(" after-reset=");
    const uint32_t stored = record->resets < HDMI_BRIDGE_DIAG_RESETS ?
                            record->resets : HDMI_BRIDGE_DIAG_RESETS;
    for (uint32_t i = 0; i < stored; i++) {
        HDMI_BRIDGE_DIAG_APPEND("%s%s", i ? "," : "",
                                hdmi_bridge_diag_reset_name(
                                    record->reset_results[i]));
    }
    if (record->resets > stored) {
        HDMI_BRIDGE_DIAG_APPEND(",+%" PRIu32, record->resets - stored);
    }
    if (record->up_after_resets != 0) {
        HDMI_BRIDGE_DIAG_APPEND(" up-after-resets=%" PRIu32,
                                record->up_after_resets);
    } else {
        HDMI_BRIDGE_DIAG_APPEND(" up-after-resets=no");
    }
    return (int)used;
}

static inline int hdmi_bridge_diag_format_newest(
    char *out, size_t cap, const hdmi_bridge_diag_t *diag, int64_t now_us,
    uint32_t kept)
{
    size_t used = 0;
    if (cap == 0) {
        return -1;
    }
    out[0] = '\0';
    char temp[16];
    hdmi_bridge_diag_temp(temp, sizeof(temp), diag->temp_valid,
                          diag->temp_decicelsius);
    HDMI_BRIDGE_DIAG_APPEND(
        "\nhdmi-bridge-diag: temp-c=%s faults=%" PRIu32 " shown=%" PRIu32
        " at-once-kept=%" PRIu32 " at-once-lost=%" PRIu32
        " later-kept=%" PRIu32 " later-lost=%" PRIu32 " silent=%" PRIu32,
        temp, diag->faults, kept,
        diag->classes[HDMI_BRIDGE_DIAG_AT_ONCE_KEPT],
        diag->classes[HDMI_BRIDGE_DIAG_AT_ONCE_LOST],
        diag->classes[HDMI_BRIDGE_DIAG_LATER_KEPT],
        diag->classes[HDMI_BRIDGE_DIAG_LATER_LOST],
        diag->classes[HDMI_BRIDGE_DIAG_SILENT]);
    HDMI_BRIDGE_DIAG_APPEND(
        "\nhdmi-bridge-polls: video=%" PRIu64 " video-failed=%" PRIu64
        " idle=%" PRIu64 " idle-failed=%" PRIu64,
        diag->polls[1], diag->poll_failures[1], diag->polls[0],
        diag->poll_failures[0]);
    for (uint32_t number = diag->faults - kept + 1; number <= diag->faults;
         number++) {
        const int n = hdmi_bridge_diag_format_fault(
            out + used, cap - used,
            &diag->records[(number - 1) % HDMI_BRIDGE_DIAG_RECORDS], now_us);
        if (n < 0) {
            return -1;
        }
        used += (size_t)n;
    }
    return (int)used;
}

/* The lines of the debugging information, each after a newline: as many of
 * the newest faults as fit in cap. Returns the length, or -1 when not even
 * the totals fit. */
static inline int hdmi_bridge_diag_format(char *out, size_t cap,
                                          const hdmi_bridge_diag_t *diag,
                                          int64_t now_us)
{
    uint32_t kept = diag->faults < HDMI_BRIDGE_DIAG_RECORDS ?
                    diag->faults : HDMI_BRIDGE_DIAG_RECORDS;
    for (;;) {
        const int written =
            hdmi_bridge_diag_format_newest(out, cap, diag, now_us, kept);
        if (written >= 0 || kept == 0) {
            return written;
        }
        kept--;
    }
}

#undef HDMI_BRIDGE_DIAG_APPEND
