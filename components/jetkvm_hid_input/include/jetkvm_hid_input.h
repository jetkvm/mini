/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "jetkvm_control.h"
#include "jetkvm_keyboard_layout.h"
#include "jetkvm_usb_hid.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Upstream applies HID RPC synchronously on its data-channel goroutine, so a
 * burst queues in SCTP and no report is dropped. The worker drains one busy
 * retry per tick (10 ms) while the host polls, so a 200 report/s scan needs
 * this much headroom to reach the host in full. */
#define JETKVM_HID_INPUT_QUEUE_LENGTH 128U
#define JETKVM_HID_INPUT_RESERVED_STATE_SLOTS 4U
#define JETKVM_HID_INPUT_KEYPRESS_RELEASE_MS 100U

/* JetKVM keeps up to 1 MiB of one paste. A paste here is one PSRAM buffer
 * that lives while it types: 64 KiB is about two hours of typing at the
 * default 120 ms a character, and it fits the PSRAM a session with Tailscale,
 * camera and microphone leaves (250 kB or more). */
#define JETKVM_HID_INPUT_PASTE_MAX_BYTES (64U * 1024U)
#ifndef JETKVM_HID_INPUT_PASTE_IDLE_TIMEOUT_MS
#define JETKVM_HID_INPUT_PASTE_IDLE_TIMEOUT_MS 10000U
#endif
/* Text typed outside a paste waits in the HID queue order; it holds at least
 * one 512-character piece of 4-byte characters. */
#define JETKVM_HID_INPUT_TYPE_TEXT_RING_BYTES 4096U
/* The transport reads the events every 25 ms; each run gives two. */
#define JETKVM_HID_INPUT_MACRO_EVENT_COUNT 16U

/* Match the Go HIDRPC keypress keepalive policy. All timestamps are monotonic
 * microseconds captured at the submission boundary, never worker run time. */
#define JETKVM_HID_KEEPALIVE_EXPECTED_INTERVAL_US 50000LL
/* Upstream tolerates 50 ms of lateness. The Mini's inbound SCTP frames share
 * the peer loop with video encoding and RTP sends, so two consecutive
 * keepalives sent 50 ms apart can reach the worker up to ~150 ms apart while
 * the browser is holding a key. A late tick still shrinks the extension by
 * its lateness, so the hold cannot outlive the client's intent by more than
 * this bound; the base extension and staleness guard are unchanged. */
#define JETKVM_HID_KEEPALIVE_MAX_LATENESS_US 150000LL
/* Keeps upstream's relation: base extension = expected interval + max lateness. */
#define JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US 200000LL
#define JETKVM_HID_KEEPALIVE_MAX_STALENESS_US 225000LL

typedef enum {
    JETKVM_HID_KEEPALIVE_ACCEPTED = 0,
    JETKVM_HID_KEEPALIVE_JITTER_ADJUSTED,
    JETKVM_HID_KEEPALIVE_REJECTED_LATE,
    JETKVM_HID_KEEPALIVE_REJECTED_STALE,
    JETKVM_HID_KEEPALIVE_INVALID_ARGUMENT,
} jetkvm_hid_keepalive_result_t;

typedef struct {
    bool initialized;
    uint32_t generation;
    uint32_t epoch;
    int64_t last_arrival_us;
    int64_t last_timer_reset_us;
} jetkvm_hid_keepalive_policy_state_t;

typedef struct {
    jetkvm_hid_keepalive_result_t result;
    int64_t extension_us;
    int64_t deadline_us;
} jetkvm_hid_keepalive_decision_t;

typedef enum {
    JETKVM_HID_INPUT_SUBMIT_ACCEPTED = 0,
    JETKVM_HID_INPUT_SUBMIT_STALE_GENERATION,
    JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL,
    JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE,
    JETKVM_HID_INPUT_SUBMIT_NOT_READY,
    JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED,
    JETKVM_HID_INPUT_SUBMIT_INVALID_ARGUMENT,
    /* A macro runs or waits, and the submit must not replace it. */
    JETKVM_HID_INPUT_SUBMIT_BUSY,
} jetkvm_hid_input_submit_result_t;

typedef struct {
    bool initialized;
    bool usb_available;
    bool accepting_input;
    uint32_t active_generation;
    uint8_t keyboard_leds;
    bool macro_active;
    uint8_t macro_run;
    uint32_t macro_event_sequence;
    uint32_t macro_step_index;
    uint32_t macro_step_count;
    uint64_t macro_state_revision;
    /* Advances with each keyboard report the host accepted. */
    uint32_t keyboard_revision;
    int64_t last_user_input_us;
    jetkvm_usb_hid_state_t usb;
    jetkvm_usb_hid_keyboard_state_t keyboard;
} jetkvm_hid_input_snapshot_t;

typedef struct {
    bool active;
    uint8_t run;
} jetkvm_hid_input_macro_event_t;

typedef struct {
    uint64_t submitted;
    uint64_t enqueued;
    uint64_t processed;
    uint64_t stale_generation_dropped;
    uint64_t queue_full_dropped;
    uint64_t absolute_move_dropped;
    uint64_t absolute_move_backpressure_dropped;
    uint64_t invalid_events;
    uint64_t macro_accepted;
    uint64_t macro_rejected;
    uint64_t macro_cancel_requests;
    uint64_t macro_cancelled;
    uint64_t macro_replaced;
    uint64_t macro_completed;
    uint64_t macro_failed;
    uint64_t paste_overflows;
    uint64_t type_text_dropped;
    uint64_t usb_errors;
    uint64_t usb_report_retries;
    /* Keyboard report latency from transport accept to USB write done. */
    uint32_t keyboard_write_last_us;
    uint32_t keyboard_write_max_us;
    /* Keyboard reports that took more than 20 ms from accept to USB write. */
    uint32_t keyboard_write_slow;
    uint64_t keyboard_reports;
    uint64_t keypress_reports;
    uint64_t absolute_mouse_reports;
    uint64_t relative_mouse_reports;
    uint64_t local_mouse_moves;
    uint64_t wheel_reports;
    uint64_t keepalives;
    uint64_t keepalives_rejected_late;
    uint64_t keepalives_rejected_stale;
    uint64_t keepalives_jitter_adjusted;
    uint64_t automatic_key_releases;
    uint64_t release_requests;
    uint64_t releases_completed;
    uint64_t release_retries;
    uint64_t release_failures;
    uint64_t release_blocked_dropped;
    uint64_t generation_changes;
    uint64_t led_updates;
    uint32_t queue_high_watermark;
    bool release_pending;
} jetkvm_hid_input_stats_t;

/** Reset all arrival history. The next valid tick becomes a fresh baseline. */
void jetkvm_hid_keepalive_policy_reset(
    jetkvm_hid_keepalive_policy_state_t *state);

/**
 * Evaluate one keepalive using its submission timestamp.
 *
 * Accepted decisions update `state` and return an absolute release deadline.
 * Rejected decisions leave `state` unchanged. A generation or epoch change
 * resets the history before evaluating the tick, preventing an old peer from
 * extending a new peer's key state. `evaluated_at_us` is used only to reject a
 * packet which itself spent longer than the staleness window in the worker
 * queue; it is never used as the base of an accepted deadline.
 */
jetkvm_hid_keepalive_decision_t jetkvm_hid_keepalive_policy_evaluate(
    jetkvm_hid_keepalive_policy_state_t *state,
    uint32_t generation,
    uint32_t epoch,
    int64_t received_at_us,
    int64_t evaluated_at_us);

/*
 * Start the CPU0 bridge worker. jetkvm_usb_hid_init() must have succeeded
 * before this call. This component does not own or uninstall the USB driver.
 */
esp_err_t jetkvm_hid_input_init(void);

/* Stop accepting input, release all HID state, and stop the bridge worker. */
esp_err_t jetkvm_hid_input_deinit(void);

/**
 * Pause or resume report acceptance while preserving the active WebRTC
 * generation and the bridge task.  Disable must run before target TinyUSB
 * teardown; enable must run after the target driver is installed again.
 */
esp_err_t jetkvm_hid_input_set_usb_available(bool available);

/*
 * Select the only WebRTC/session generation allowed to submit HID input.
 * Changing generation flushes the queue and places release-all at its head.
 * Generation zero is reserved for "no active peer".
 */
esp_err_t jetkvm_hid_input_set_active_generation(uint32_t generation);

/*
 * Invalidate generation if it is still active, flush pending input and enqueue
 * a high-priority release-all. A stale invalidate is an idempotent no-op.
 */
esp_err_t jetkvm_hid_input_invalidate_generation(uint32_t generation);

/* Flush pending input and asynchronously execute release-all on the worker. */
esp_err_t jetkvm_hid_input_release_all(void);

/*
 * Copy and enqueue one validated HIDRPC event without blocking, except that
 * the first piece of a paste waits up to 20 ms for the macro mailbox. This
 * function always uses a zero-tick queue operation and never calls the USB
 * driver.
 * Keyboard macros are copied into a fixed-size, single-entry latest mailbox.
 * Macro delays are handled by the worker's timer state machine and therefore
 * never block a regular key-up, cancellation, or generation teardown.
 */
jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_event(
    uint32_t generation, const jetkvm_hidrpc_event_t *event);

/* Unreliable movement preserves buttons from accepted reliable reports. */
jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_movement(
    uint32_t generation, const jetkvm_hidrpc_event_t *event);

/**
 * Queue a device-owned move of the mouse that is on (see
 * jetkvm_usb_hid_mouse_move) without requiring a live WebRTC generation. This
 * is reserved for persisted local automation such as the mouse jiggler and
 * still traverses the single USB worker/release barrier.
 */
esp_err_t jetkvm_hid_input_submit_local_mouse_move(int8_t dx, int8_t dy);

/**
 * Queue one keyboard, mouse or wheel report of an API token without a live
 * WebRTC generation. It goes through the single USB worker as browser input
 * does, and every release barrier still drops it. A keyboard report cancels a
 * running macro. The caller decides whether a token may send input now. The
 * call never blocks.
 */
jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_local_event(
    const jetkvm_hidrpc_event_t *event);

/* A macro from any source runs or waits in the mailbox. */
bool jetkvm_hid_input_macro_busy(void);

/**
 * Queue a device-owned keyboard macro without a live WebRTC generation, for
 * MQTT and runKeyboardMacro. It shares the one-entry macro mailbox: with
 * `replace`, it replaces a running or pending macro as a browser macro does;
 * without it, it returns BUSY when a macro from any source runs or waits.
 * A browser macro, browser key input, a cancel, a generation change and
 * every release barrier cancel it. The call never blocks.
 */
jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_local_macro(
    const jetkvm_hidrpc_macro_step_t *steps, uint32_t step_count,
    bool replace);

typedef enum {
    /* Replaced, cancelled, failed, or not the last macro of a token. */
    JETKVM_HID_INPUT_TOKEN_MACRO_STOPPED = 0,
    JETKVM_HID_INPUT_TOKEN_MACRO_RUNNING,
    /* Every step reached the USB host. */
    JETKVM_HID_INPUT_TOKEN_MACRO_COMPLETED,
} jetkvm_hid_input_token_macro_state_t;

/**
 * jetkvm_hid_input_submit_local_macro() without `replace`, for an API token.
 * `*run` names the accepted macro for the two calls below, so that the token
 * waits for and stops only its own macro: a macro of a person can replace it
 * at any time. One token macro at a time: the calls below know the last one.
 */
jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_token_macro(
    const jetkvm_hidrpc_macro_step_t *steps, uint32_t step_count,
    uint32_t *run);
jetkvm_hid_input_token_macro_state_t jetkvm_hid_input_token_macro_state(
    uint32_t run);
/* Stops the macro `run` and releases its keys. No effect on other input. */
void jetkvm_hid_input_cancel_token_macro(uint32_t run);

/*
 * The start and end of each macro and paste, with its run ID, in order. A run
 * that is dropped before it starts has only its end. Copies the events after
 * *sequence and advances it; the oldest are lost when more than
 * JETKVM_HID_INPUT_MACRO_EVENT_COUNT are unread.
 */
size_t jetkvm_hid_input_read_macro_events(
    uint32_t *sequence, jetkvm_hid_input_macro_event_t *events,
    size_t capacity);

void jetkvm_hid_input_set_keyboard_layout(
    const jetkvm_keyboard_layout_t *layout);

/** Monotonic timestamp of the last successfully delivered user/HID report. */
int64_t jetkvm_hid_input_last_user_input_us(void);

/* Upstream attemptHidWriteRecovery: after three consecutive keyboard report
 * timeouts while the gadget is configured, the owner reconnects the gadget,
 * at most once every 30 s.  The handler runs on the HID worker and must hand
 * the reconnect to another task; the worker is what the reconnect waits for. */
typedef void (*jetkvm_hid_write_recovery_fn)(unsigned consecutive_timeouts,
                                             void *ctx);
esp_err_t jetkvm_hid_input_set_write_recovery_handler(
    jetkvm_hid_write_recovery_fn handler, void *ctx);

/* Called on the HID worker right after the host accepted a keyboard report
 * that changed the keys-down state, including automatic releases. The handler
 * must not block; it exists so a consumer can push the new state at once
 * instead of discovering it on its next poll. */
typedef void (*jetkvm_hid_keyboard_changed_fn)(void *ctx);
esp_err_t jetkvm_hid_input_set_keyboard_changed_handler(
    jetkvm_hid_keyboard_changed_fn handler, void *ctx);

esp_err_t jetkvm_hid_input_get_snapshot(
    jetkvm_hid_input_snapshot_t *snapshot);
esp_err_t jetkvm_hid_input_get_stats(jetkvm_hid_input_stats_t *stats);

/* Adapters for jetkvm_control_context_t state callbacks. */
bool jetkvm_hid_input_get_keyboard_led_state(
    jetkvm_keyboard_led_state_t *state, void *ctx);
bool jetkvm_hid_input_get_key_down_state(
    jetkvm_hidrpc_keyboard_report_t *state, void *ctx);
bool jetkvm_hid_input_get_usb_state(jetkvm_usb_state_t *state, void *ctx);
bool jetkvm_hid_input_get_usb_configuration(
    jetkvm_usb_configuration_snapshot_t *snapshot, void *ctx);
jetkvm_usb_wake_result_t jetkvm_hid_input_wake_host(void *ctx);

#ifdef __cplusplus
}
#endif
