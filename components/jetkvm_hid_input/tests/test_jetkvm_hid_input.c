#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_timer.h"
#include "fake_runtime.h"
#include "jetkvm_hid_input.h"

static void sleep_ms(unsigned milliseconds)
{
    struct timespec delay = {
        .tv_sec = milliseconds / 1000U,
        .tv_nsec = (long)(milliseconds % 1000U) * 1000000L,
    };
    nanosleep(&delay, NULL);
}

static bool wait_for_reports(size_t count, unsigned timeout_ms)
{
    for (unsigned elapsed = 0; elapsed < timeout_ms; ++elapsed) {
        if (fake_usb_report_count() >= count) {
            return true;
        }
        sleep_ms(1U);
    }
    return false;
}

static jetkvm_hid_input_snapshot_t snapshot(void)
{
    jetkvm_hid_input_snapshot_t value;
    assert(jetkvm_hid_input_get_snapshot(&value) == ESP_OK);
    return value;
}

static bool wait_for_macro_active(bool active, unsigned timeout_ms)
{
    for (unsigned elapsed = 0; elapsed < timeout_ms; ++elapsed) {
        if (snapshot().macro_active == active) {
            return true;
        }
        sleep_ms(1U);
    }
    return false;
}

static uint32_t s_event_cursor;

static void skip_macro_events(void)
{
    s_event_cursor = snapshot().macro_event_sequence;
}

static void expect_macro_events(const jetkvm_hid_input_macro_event_t *expected,
                                size_t count)
{
    jetkvm_hid_input_macro_event_t events[JETKVM_HID_INPUT_MACRO_EVENT_COUNT];
    size_t read = 0U;
    for (unsigned elapsed = 0U; read < count && elapsed < 500U; ++elapsed) {
        read += jetkvm_hid_input_read_macro_events(
            &s_event_cursor, events + read,
            JETKVM_HID_INPUT_MACRO_EVENT_COUNT - read);
        if (read < count) {
            sleep_ms(1U);
        }
    }
    if (read != count) {
        fprintf(stderr, "expected %zu macro events, read %zu:", count, read);
        for (size_t i = 0U; i < read; ++i) {
            fprintf(stderr, " %d/%u", events[i].active, events[i].run);
        }
        fprintf(stderr, "\n");
    }
    assert(read == count);
    for (size_t i = 0U; i < count; ++i) {
        assert(events[i].active == expected[i].active);
        assert(events[i].run == expected[i].run);
    }
}

#define EXPECT_MACRO_EVENTS(...)                                           \
    do {                                                                   \
        const jetkvm_hid_input_macro_event_t expected_events[] = {         \
            __VA_ARGS__                                                    \
        };                                                                 \
        expect_macro_events(expected_events,                               \
                            sizeof(expected_events) /                      \
                                sizeof(expected_events[0]));               \
    } while (0)

static void encode_step(uint8_t *wire, uint8_t modifier, uint8_t key,
                        uint16_t delay_ms)
{
    memset(wire, 0, JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE);
    wire[0] = modifier;
    wire[1] = key;
    wire[7] = (uint8_t)(delay_ms >> 8);
    wire[8] = (uint8_t)delay_ms;
}

static jetkvm_hid_input_submit_result_t submit_macro(
    uint32_t generation, uint8_t run, const uint8_t *wire,
    uint32_t step_count)
{
    jetkvm_hidrpc_event_t event = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_MACRO_REPORT,
        .data.macro = {
            .run = run,
            .step_count = step_count,
            .encoded_steps = wire,
            .encoded_steps_size =
                (size_t)step_count * JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE,
        },
    };
    return jetkvm_hid_input_submit_event(generation, &event);
}

static jetkvm_hid_keepalive_decision_t evaluate_keepalive(
    jetkvm_hid_keepalive_policy_state_t *state, uint32_t generation,
    uint32_t epoch, int64_t received_at_us,
    jetkvm_hid_keepalive_result_t expected)
{
    jetkvm_hid_keepalive_decision_t decision =
        jetkvm_hid_keepalive_policy_evaluate(
            state, generation, epoch, received_at_us, received_at_us);
    assert(decision.result == expected);
    return decision;
}

static void test_keepalive_policy_thresholds(void)
{
    const int64_t start = 1000000;
    jetkvm_hid_keepalive_policy_state_t state = {0};

    jetkvm_hid_keepalive_decision_t decision = evaluate_keepalive(
        &state, 1U, 7U, start, JETKVM_HID_KEEPALIVE_ACCEPTED);
    assert(decision.extension_us ==
           JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US);
    assert(decision.deadline_us ==
           start + JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US);

    decision = evaluate_keepalive(
        &state, 1U, 7U,
        start + JETKVM_HID_KEEPALIVE_EXPECTED_INTERVAL_US,
        JETKVM_HID_KEEPALIVE_ACCEPTED);
    assert(decision.extension_us ==
           JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US);

    jetkvm_hid_keepalive_policy_reset(&state);
    (void)evaluate_keepalive(
        &state, 1U, 7U, start, JETKVM_HID_KEEPALIVE_ACCEPTED);
    decision = evaluate_keepalive(
        &state, 1U, 7U,
        start + JETKVM_HID_KEEPALIVE_EXPECTED_INTERVAL_US + 1,
        JETKVM_HID_KEEPALIVE_JITTER_ADJUSTED);
    assert(decision.extension_us ==
           JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US - 1);

    jetkvm_hid_keepalive_policy_reset(&state);
    (void)evaluate_keepalive(
        &state, 1U, 7U, start, JETKVM_HID_KEEPALIVE_ACCEPTED);
    decision = evaluate_keepalive(
        &state, 1U, 7U,
        start + JETKVM_HID_KEEPALIVE_EXPECTED_INTERVAL_US +
            JETKVM_HID_KEEPALIVE_MAX_LATENESS_US,
        JETKVM_HID_KEEPALIVE_JITTER_ADJUSTED);
    assert(decision.extension_us ==
           JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US -
               JETKVM_HID_KEEPALIVE_MAX_LATENESS_US);

    jetkvm_hid_keepalive_policy_state_t before = state;
    decision = evaluate_keepalive(
        &state, 1U, 7U,
        state.last_arrival_us +
            JETKVM_HID_KEEPALIVE_EXPECTED_INTERVAL_US +
            JETKVM_HID_KEEPALIVE_MAX_LATENESS_US + 1,
        JETKVM_HID_KEEPALIVE_REJECTED_LATE);
    assert(decision.extension_us == 0 && decision.deadline_us == 0);
    assert(memcmp(&state, &before, sizeof(state)) == 0);

    jetkvm_hid_keepalive_policy_reset(&state);
    (void)evaluate_keepalive(
        &state, 1U, 7U, start, JETKVM_HID_KEEPALIVE_ACCEPTED);
    before = state;
    (void)evaluate_keepalive(
        &state, 1U, 7U,
        start + JETKVM_HID_KEEPALIVE_MAX_STALENESS_US + 1,
        JETKVM_HID_KEEPALIVE_REJECTED_STALE);
    assert(memcmp(&state, &before, sizeof(state)) == 0);

    /* Go uses a strict greater-than staleness test. The exact 225 ms edge is
     * therefore classified by the tighter lateness guard, not stale. */
    (void)evaluate_keepalive(
        &state, 1U, 7U,
        start + JETKVM_HID_KEEPALIVE_MAX_STALENESS_US,
        JETKVM_HID_KEEPALIVE_REJECTED_LATE);
    assert(memcmp(&state, &before, sizeof(state)) == 0);
}

static void test_keepalive_arrival_deadline_and_isolation(void)
{
    const int64_t start = 2000000;
    jetkvm_hid_keepalive_policy_state_t state = {0};
    (void)evaluate_keepalive(
        &state, 3U, 11U, start, JETKVM_HID_KEEPALIVE_ACCEPTED);

    /* 25 ms late: the extension shrinks by the lateness. */
    const int64_t received_at = start + 75000;
    const int64_t expected_extension =
        JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US - 25000;
    const int64_t worker_before_deadline =
        received_at + expected_extension - 10000;
    jetkvm_hid_keepalive_decision_t decision =
        jetkvm_hid_keepalive_policy_evaluate(
            &state, 3U, 11U, received_at, worker_before_deadline);
    assert(decision.result == JETKVM_HID_KEEPALIVE_JITTER_ADJUSTED);
    assert(decision.extension_us == expected_extension);
    assert(decision.deadline_us == received_at + expected_extension);

    /* Simulated worker queue delay cannot move this fixed arrival deadline. */
    const int64_t worker_after_deadline = decision.deadline_us + 10000;
    assert(decision.deadline_us - worker_before_deadline == 10000);
    assert(decision.deadline_us < worker_after_deadline);
    assert(decision.deadline_us !=
           worker_before_deadline +
               JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US);

    /* A packet that has itself sat in the worker queue past the staleness
     * budget cannot resurrect a release timer, even as a first tick. */
    jetkvm_hid_keepalive_policy_state_t queued = {0};
    decision = jetkvm_hid_keepalive_policy_evaluate(
        &queued, 8U, 1U, start,
        start + JETKVM_HID_KEEPALIVE_MAX_STALENESS_US + 1);
    assert(decision.result == JETKVM_HID_KEEPALIVE_REJECTED_STALE);
    assert(!queued.initialized);

    /* A new generation or flush epoch receives a fresh first-tick baseline,
     * even when it starts well beyond the previous staleness window. */
    decision = evaluate_keepalive(
        &state, 4U, 11U, start + 1000000,
        JETKVM_HID_KEEPALIVE_ACCEPTED);
    assert(decision.extension_us ==
           JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US);
    assert(state.generation == 4U && state.epoch == 11U);
    decision = evaluate_keepalive(
        &state, 4U, 12U, start + 2000000,
        JETKVM_HID_KEEPALIVE_ACCEPTED);
    assert(state.generation == 4U && state.epoch == 12U);

    /* Queue-front insertion can expose an older packet after a newer one.
     * It must be rejected without rolling policy state backwards. */
    jetkvm_hid_keepalive_policy_state_t before = state;
    (void)evaluate_keepalive(
        &state, 4U, 12U, state.last_arrival_us - 1,
        JETKVM_HID_KEEPALIVE_REJECTED_LATE);
    assert(memcmp(&state, &before, sizeof(state)) == 0);

    assert(jetkvm_hid_keepalive_policy_evaluate(
               NULL, 4U, 12U, start, start).result ==
           JETKVM_HID_KEEPALIVE_INVALID_ARGUMENT);
    assert(jetkvm_hid_keepalive_policy_evaluate(
               &state, 0U, 12U, start, start).result ==
           JETKVM_HID_KEEPALIVE_INVALID_ARGUMENT);
    assert(jetkvm_hid_keepalive_policy_evaluate(
               &state, 4U, 12U, start, start - 1).result ==
           JETKVM_HID_KEEPALIVE_INVALID_ARGUMENT);
}

static void test_completion(uint64_t *last_revision)
{
    uint8_t wire[2U * JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0x02U, 0x04U, 5U);
    encode_step(wire + JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE, 0U, 0U, 5U);
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_macro(1U, 7U, wire, 2U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    assert(wait_for_macro_active(false, 100U));
    EXPECT_MACRO_EVENTS({ true, 7U }, { false, 7U });
    fake_keyboard_report_t first = fake_usb_report_at(0U);
    fake_keyboard_report_t second = fake_usb_report_at(1U);
    assert(first.modifier == 0x02U && first.keys[0] == 0x04U);
    assert(second.modifier == 0U && second.keys[0] == 0U);

    jetkvm_hid_input_stats_t stats;
    assert(jetkvm_hid_input_get_stats(&stats) == ESP_OK);
    assert(stats.macro_accepted == 1U);
    assert(stats.macro_completed == 1U);
    jetkvm_hid_input_snapshot_t state = snapshot();
    assert(state.macro_state_revision > *last_revision);
    *last_revision = state.macro_state_revision;
}

static void test_cancel_during_delay(uint64_t *last_revision)
{
    uint8_t wire[JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x05U, 500U);
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_macro(1U, 200U, wire, 1U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    assert(wait_for_macro_active(true, 100U));
    assert(snapshot().macro_run == 200U);
    int64_t cancel_at = esp_timer_get_time();
    jetkvm_hidrpc_event_t cancel = {
        .type = JETKVM_HIDRPC_EVENT_CANCEL_KEYBOARD_MACRO_REPORT,
    };
    assert(jetkvm_hid_input_submit_event(1U, &cancel) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_active(false, 100U));
    assert(wait_for_reports(2U, 100U));
    fake_keyboard_report_t clear = fake_usb_report_at(1U);
    assert(clear.modifier == 0U && clear.keys[0] == 0U);
    assert(clear.timestamp_us - cancel_at < 100000);

    jetkvm_hid_input_stats_t stats;
    assert(jetkvm_hid_input_get_stats(&stats) == ESP_OK);
    assert(stats.macro_cancel_requests >= 1U);
    assert(stats.macro_cancelled >= 1U);
    jetkvm_hid_input_snapshot_t state = snapshot();
    assert(!state.macro_active && state.macro_run == 0U);
    assert(state.macro_state_revision > *last_revision);
    *last_revision = state.macro_state_revision;
    EXPECT_MACRO_EVENTS({ true, 200U }, { false, 200U });
}

static void test_replacement_has_zero_barrier(uint64_t *last_revision)
{
    uint8_t old_wire[JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    uint8_t new_wire[2U * JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(old_wire, 0U, 0x06U, 500U);
    encode_step(new_wire, 0U, 0x07U, 5U);
    encode_step(new_wire + JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE,
                0U, 0U, 5U);
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_macro(1U, 1U, old_wire, 1U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    assert(submit_macro(1U, 2U, new_wire, 2U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(4U, 150U));
    assert(wait_for_macro_active(false, 100U));
    EXPECT_MACRO_EVENTS({ true, 1U }, { false, 1U }, { true, 2U },
                        { false, 2U });
    assert(fake_usb_report_at(0U).keys[0] == 0x06U);
    assert(fake_usb_report_at(1U).keys[0] == 0U);
    assert(fake_usb_report_at(2U).keys[0] == 0x07U);

    jetkvm_hid_input_stats_t stats;
    assert(jetkvm_hid_input_get_stats(&stats) == ESP_OK);
    assert(stats.macro_replaced >= 1U);
    jetkvm_hid_input_snapshot_t state = snapshot();
    assert(state.macro_state_revision > *last_revision);
    *last_revision = state.macro_state_revision;
}

static void test_normal_key_up_not_delayed(void)
{
    uint8_t wire[JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x08U, 500U);
    fake_usb_reset_log();
    assert(submit_macro(1U, 0U, wire, 1U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));

    jetkvm_hidrpc_event_t key_up = {
        .type = JETKVM_HIDRPC_EVENT_KEYPRESS_REPORT,
        .data.keypress = {.key = 0x08U, .pressed = false},
    };
    int64_t submitted_at = esp_timer_get_time();
    assert(jetkvm_hid_input_submit_event(1U, &key_up) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_active(false, 100U));
    assert(wait_for_reports(3U, 100U));
    fake_keyboard_report_t final = fake_usb_report_at(2U);
    assert(final.keys[0] == 0U);
    assert(final.timestamp_us - submitted_at < 100000);
}

static void test_paste_before_init_is_not_ready(void)
{
    jetkvm_hidrpc_event_t event = {
        .type = JETKVM_HIDRPC_EVENT_TYPE_TEXT,
        .data.type_text = {
            .paste = true,
            .first = true,
            .run = 1U,
            .text = (const uint8_t *)"1",
            .text_size = 1U,
        },
    };
    assert(jetkvm_hid_input_submit_event(1U, &event) ==
           JETKVM_HID_INPUT_SUBMIT_NOT_READY);
}

static void submit_key(uint8_t key, bool pressed)
{
    jetkvm_hidrpc_event_t event = {
        .type = JETKVM_HIDRPC_EVENT_KEYPRESS_REPORT,
        .data.keypress = {.key = key, .pressed = pressed},
    };
    assert(jetkvm_hid_input_submit_event(1U, &event) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
}

static bool wait_for_keyboard_revision(uint32_t revision, unsigned timeout_ms)
{
    for (unsigned elapsed = 0; elapsed < timeout_ms; ++elapsed) {
        if (snapshot().keyboard_revision == revision) {
            return true;
        }
        sleep_ms(1U);
    }
    return false;
}

/* A press and its release advance the keyboard revision twice, so a reader
 * that polls after both still sees a change; auto-repeated key downs leave
 * the keys as they were and do not advance it. */
static void test_keyboard_revision_counts_changes(void)
{
    const uint32_t start = snapshot().keyboard_revision;
    submit_key(0x73U, true);
    assert(wait_for_keyboard_revision(start + 1U, 100U));
    submit_key(0x73U, true);
    submit_key(0x73U, true);
    submit_key(0x73U, false);
    assert(wait_for_keyboard_revision(start + 2U, 100U));
    sleep_ms(20U);
    assert(snapshot().keyboard_revision == start + 2U);
    assert(snapshot().keyboard.keycodes[0] == 0U);
}

static void test_generation_change_cancels_and_releases(void)
{
    uint8_t wire[2U * JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x09U, 500U);
    encode_step(wire + JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE,
                0U, 0x0aU, 1U);
    fake_usb_reset_log();
    assert(submit_macro(1U, 0U, wire, 2U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    int64_t changed_at = esp_timer_get_time();
    assert(jetkvm_hid_input_set_active_generation(2U) == ESP_OK);
    assert(esp_timer_get_time() - changed_at < 100000);
    assert(wait_for_macro_active(false, 100U));
    for (unsigned elapsed = 0; elapsed < 100U &&
                               fake_usb_release_all_count() == 0U;
         ++elapsed) {
        sleep_ms(1U);
    }
    assert(fake_usb_release_all_count() >= 1U);
    sleep_ms(550U);
    size_t reports = fake_usb_report_count();
    for (size_t i = 0; i < reports; ++i) {
        assert(fake_usb_report_at(i).keys[0] != 0x0aU);
    }
}

static void test_fixed_limit_rejection(void)
{
    uint8_t wire[(JETKVM_HIDRPC_MACRO_MAX_STEPS + 1U) *
                 JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE] = { 0 };
    jetkvm_hid_input_stats_t before;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);
    assert(submit_macro(2U, 0U, wire,
                        JETKVM_HIDRPC_MACRO_MAX_STEPS + 1U) ==
           JETKVM_HID_INPUT_SUBMIT_INVALID_ARGUMENT);
    jetkvm_hid_input_stats_t after;
    assert(jetkvm_hid_input_get_stats(&after) == ESP_OK);
    assert(after.macro_rejected == before.macro_rejected + 1U);
}

static void test_usb_pause_preserves_latest_generation(void)
{
    jetkvm_hid_input_snapshot_t before = snapshot();
    assert(before.initialized);
    assert(before.usb_available);
    assert(before.active_generation == 2U);
    assert(before.accepting_input);
    fake_usb_emit_led(0x02U);
    assert(snapshot().keyboard_leds == 0x02U);

    assert(jetkvm_hid_input_set_usb_available(false) == ESP_OK);
    jetkvm_hid_input_snapshot_t paused = snapshot();
    assert(paused.initialized);
    assert(!paused.usb_available);
    assert(!paused.accepting_input);
    assert(paused.active_generation == 2U);
    assert(paused.keyboard_leds == 0U);
    fake_usb_emit_led(0x04U);
    assert(snapshot().keyboard_leds == 0U);

    jetkvm_hidrpc_event_t key = {
        .type = JETKVM_HIDRPC_EVENT_KEYPRESS_REPORT,
        .data.keypress = {.key = 0x04U, .pressed = true},
    };
    assert(jetkvm_hid_input_submit_event(2U, &key) ==
           JETKVM_HID_INPUT_SUBMIT_NOT_READY);

    /* A peer replacement while target USB is off updates the retained truth
     * without accidentally reopening report acceptance. */
    unsigned releases_while_paused = fake_usb_release_all_count();
    assert(jetkvm_hid_input_set_active_generation(3U) == ESP_OK);
    sleep_ms(20U);
    assert(fake_usb_release_all_count() == releases_while_paused);
    paused = snapshot();
    assert(paused.active_generation == 3U);
    assert(!paused.usb_available);
    assert(!paused.accepting_input);

    assert(jetkvm_hid_input_set_usb_available(true) == ESP_OK);
    jetkvm_hid_input_snapshot_t resumed = snapshot();
    assert(resumed.usb_available);
    assert(resumed.accepting_input);
    assert(resumed.active_generation == 3U);
    fake_usb_emit_led(0x01U);
    assert(snapshot().keyboard_leds == 0x01U);
    assert(jetkvm_hid_input_submit_event(2U, &key) ==
           JETKVM_HID_INPUT_SUBMIT_STALE_GENERATION);
    assert(jetkvm_hid_input_submit_event(3U, &key) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
}

static bool wait_for_local_mouse_reports(uint64_t count, unsigned timeout_ms)
{
    for (unsigned elapsed = 0U; elapsed < timeout_ms; ++elapsed) {
        jetkvm_hid_input_stats_t stats;
        assert(jetkvm_hid_input_get_stats(&stats) == ESP_OK);
        if (stats.local_mouse_moves >= count) {
            return true;
        }
        sleep_ms(1U);
    }
    return false;
}

static void test_local_mouse_without_live_generation(void)
{
    jetkvm_hid_input_stats_t before;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);
    int64_t previous_input_us = jetkvm_hid_input_last_user_input_us();
    assert(jetkvm_hid_input_submit_local_mouse_move(2, -3) == ESP_OK);
    assert(wait_for_local_mouse_reports(
        before.local_mouse_moves + 1U, 100U));
    assert(fake_usb_last_mouse_move().x == 2 &&
           fake_usb_last_mouse_move().y == -3);
    assert(jetkvm_hid_input_last_user_input_us() >= previous_input_us);

    /* Persisted automation must keep working after the browser generation is
     * gone; it still shares the worker's release-all barrier. */
    assert(jetkvm_hid_input_invalidate_generation(3U) == ESP_OK);
    assert(!snapshot().accepting_input);
    assert(jetkvm_hid_input_submit_local_mouse_move(-1, 1) == ESP_OK);
    assert(wait_for_local_mouse_reports(
        before.local_mouse_moves + 2U, 100U));
    assert(fake_usb_last_mouse_move().x == -1 &&
           fake_usb_last_mouse_move().y == 1);
}

static jetkvm_hidrpc_macro_step_t macro_step(uint8_t key, uint16_t delay_ms)
{
    return (jetkvm_hidrpc_macro_step_t){.keys = {key}, .delay_ms = delay_ms};
}

static bool report_log_has_key(uint8_t key)
{
    for (size_t i = 0U; i < fake_usb_report_count(); ++i) {
        if (fake_usb_report_at(i).keys[0] == key) {
            return true;
        }
    }
    return false;
}

/* MQTT and runKeyboardMacro type without a browser session. */
static void test_local_macro_without_live_generation(void)
{
    assert(!snapshot().accepting_input);
    const jetkvm_hidrpc_macro_step_t steps[] = {
        macro_step(0x0bU, 5U), macro_step(0U, 5U),
    };
    fake_usb_reset_log();
    assert(jetkvm_hid_input_submit_local_macro(steps, 2U, false) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    assert(wait_for_macro_active(false, 100U));
    assert(fake_usb_report_at(0U).keys[0] == 0x0bU);
    assert(fake_usb_report_at(1U).keys[0] == 0U);
}

/* An MQTT macro (no replace) is dropped while a browser macro runs, and the
 * browser macro goes on. */
static void test_local_macro_does_not_interrupt_browser_macro(void)
{
    assert(jetkvm_hid_input_set_active_generation(4U) == ESP_OK);
    /* Let the release of the generation change reach the log first. */
    sleep_ms(20U);
    uint8_t wire[2U * JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x0cU, 60U);
    encode_step(wire + JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE, 0U, 0x0dU, 5U);
    fake_usb_reset_log();
    assert(submit_macro(4U, 0U, wire, 2U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    /* The worker holds the macro mutex while it takes the browser macro
     * from the mailbox; a local macro submitted then gets BACKPRESSURE. */
    assert(wait_for_macro_active(true, 100U));
    const jetkvm_hidrpc_macro_step_t steps[] = {macro_step(0x0eU, 5U)};
    assert(jetkvm_hid_input_submit_local_macro(steps, 1U, false) ==
           JETKVM_HID_INPUT_SUBMIT_BUSY);
    assert(wait_for_reports(1U, 100U));
    assert(jetkvm_hid_input_submit_local_macro(steps, 1U, false) ==
           JETKVM_HID_INPUT_SUBMIT_BUSY);
    assert(wait_for_reports(2U, 200U));
    assert(wait_for_macro_active(false, 100U));
    assert(fake_usb_report_at(0U).keys[0] == 0x0cU);
    assert(fake_usb_report_at(1U).keys[0] == 0x0dU);
    assert(!report_log_has_key(0x0eU));
}

/* A browser macro replaces a device-owned macro, and runKeyboardMacro
 * (replace) replaces a browser macro. */
static void test_local_macro_replacement(void)
{
    const jetkvm_hidrpc_macro_step_t slow[] = {
        macro_step(0x0fU, 500U), macro_step(0x10U, 5U),
    };
    fake_usb_reset_log();
    assert(jetkvm_hid_input_submit_local_macro(slow, 2U, false) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    uint8_t wire[JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x11U, 500U);
    assert(submit_macro(4U, 0U, wire, 1U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(3U, 100U));
    assert(fake_usb_report_at(1U).keys[0] == 0U);
    assert(fake_usb_report_at(2U).keys[0] == 0x11U);

    const jetkvm_hidrpc_macro_step_t quick[] = {
        macro_step(0x12U, 5U), macro_step(0U, 5U),
    };
    assert(jetkvm_hid_input_submit_local_macro(quick, 2U, true) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(6U, 100U));
    assert(wait_for_macro_active(false, 100U));
    assert(fake_usb_report_at(3U).keys[0] == 0U);
    assert(fake_usb_report_at(4U).keys[0] == 0x12U);
    assert(fake_usb_report_at(5U).keys[0] == 0U);
    assert(!report_log_has_key(0x10U));
}

static bool wait_for_mouse_reports(size_t count, unsigned timeout_ms)
{
    for (unsigned elapsed = 0; elapsed < timeout_ms; ++elapsed) {
        if (fake_usb_mouse_count() >= count) {
            return true;
        }
        sleep_ms(1U);
    }
    return fake_usb_mouse_count() >= count;
}

/* An API token clicks and types with no browser session. */
static void test_local_events_without_live_generation(void)
{
    const unsigned releases = fake_usb_release_all_count();
    assert(jetkvm_hid_input_invalidate_generation(4U) == ESP_OK);
    assert(!snapshot().accepting_input);
    for (unsigned elapsed = 0; elapsed < 100U &&
                               fake_usb_release_all_count() == releases;
         ++elapsed) {
        sleep_ms(1U);
    }
    assert(fake_usb_release_all_count() > releases);
    fake_usb_reset_log();
    const size_t mouse_before = fake_usb_mouse_count();
    jetkvm_hidrpc_event_t press = {
        .type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT,
        .data.abs_mouse = {.x = 1200, .y = 3400, .buttons = 1U},
    };
    jetkvm_hidrpc_event_t release = press;
    release.data.abs_mouse.buttons = 0U;
    assert(jetkvm_hid_input_submit_local_event(&press) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(jetkvm_hid_input_submit_local_event(&release) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_mouse_reports(mouse_before + 2U, 100U));
    fake_mouse_report_t pressed = fake_usb_mouse_at(mouse_before);
    assert(!pressed.relative && pressed.x == 1200 && pressed.y == 3400 &&
           pressed.buttons == 1U);
    assert(fake_usb_mouse_at(mouse_before + 1U).buttons == 0U);

    jetkvm_hidrpc_event_t keys = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT,
        .data.keyboard = {.modifier = 0x02U, .keys = {0x04U}},
    };
    assert(jetkvm_hid_input_submit_local_event(&keys) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    assert(fake_usb_report_at(0U).modifier == 0x02U &&
           fake_usb_report_at(0U).keys[0] == 0x04U);
    keys.data.keyboard = (jetkvm_hidrpc_keyboard_report_t){0};
    assert(jetkvm_hid_input_submit_local_event(&keys) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));

    jetkvm_hidrpc_event_t keepalive = {
        .type = JETKVM_HIDRPC_EVENT_KEYPRESS_KEEPALIVE_REPORT,
    };
    assert(jetkvm_hid_input_submit_local_event(&keepalive) ==
           JETKVM_HID_INPUT_SUBMIT_INVALID_ARGUMENT);

    fake_usb_reset_log();
    jetkvm_hidrpc_event_t key_down = {
        .type = JETKVM_HIDRPC_EVENT_KEYPRESS_REPORT,
        .data.keypress = {.key = 0x04U, .pressed = true},
    };
    assert(jetkvm_hid_input_submit_local_event(&key_down) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 500U));
    assert(fake_usb_report_at(0U).keys[0] == 0x04U);
    assert(fake_usb_report_at(1U).keys[0] == 0U);

    const unsigned releases_before = fake_usb_release_all_count();
    fake_queue_fail_next_send();
    assert(jetkvm_hid_input_submit_local_event(&release) ==
           JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL);
    sleep_ms(30U);
    assert(fake_usb_release_all_count() == releases_before);

    assert(jetkvm_hid_input_submit_local_event(&press) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    fake_queue_fail_next_send();
    assert(jetkvm_hid_input_submit_local_event(&release) ==
           JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL);
    for (unsigned elapsed = 0; elapsed < 100U &&
                               fake_usb_release_all_count() == releases_before;
         ++elapsed) {
        sleep_ms(1U);
    }
    assert(fake_usb_release_all_count() > releases_before);
}

/* A token that types in pieces waits for each piece: busy covers the macro
 * from its submit to its last step. A key report of a token stops it. */
static void test_macro_busy_and_local_key_cancel(void)
{
    assert(!jetkvm_hid_input_macro_busy());
    const jetkvm_hidrpc_macro_step_t slow[] = {
        macro_step(0x15U, 300U), macro_step(0x16U, 5U), macro_step(0U, 5U),
    };
    fake_usb_reset_log();
    assert(jetkvm_hid_input_submit_local_macro(slow, 3U, false) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(jetkvm_hid_input_macro_busy());
    assert(wait_for_reports(1U, 100U));
    assert(jetkvm_hid_input_macro_busy());

    jetkvm_hidrpc_event_t keys = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT,
        .data.keyboard = {.keys = {0x17U}},
    };
    assert(jetkvm_hid_input_submit_local_event(&keys) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_active(false, 100U));
    assert(!jetkvm_hid_input_macro_busy());
    sleep_ms(350U);
    assert(!report_log_has_key(0x16U));
    assert(report_log_has_key(0x17U));
    keys.data.keyboard = (jetkvm_hidrpc_keyboard_report_t){0};
    assert(jetkvm_hid_input_submit_local_event(&keys) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    sleep_ms(20U);
}

static bool wait_for_token_macro(
    uint32_t run, jetkvm_hid_input_token_macro_state_t state,
    uint32_t timeout_ms)
{
    for (uint32_t waited = 0U; waited < timeout_ms; waited += 5U) {
        if (jetkvm_hid_input_token_macro_state(run) == state) {
            return true;
        }
        sleep_ms(5U);
    }
    return jetkvm_hid_input_token_macro_state(run) == state;
}

static void test_token_macro_reports_how_it_ended(void)
{
    const jetkvm_hidrpc_macro_step_t quick[] = {
        macro_step(0x18U, 20U), macro_step(0x19U, 5U), macro_step(0U, 5U),
    };
    const jetkvm_hidrpc_macro_step_t slow[] = {
        macro_step(0x18U, 300U), macro_step(0x19U, 5U), macro_step(0U, 5U),
    };
    uint32_t run = 0U;
    fake_usb_reset_log();
    assert(jetkvm_hid_input_submit_token_macro(quick, 3U, &run) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(run != 0U);
    assert(jetkvm_hid_input_token_macro_state(run) ==
           JETKVM_HID_INPUT_TOKEN_MACRO_RUNNING);
    assert(wait_for_token_macro(run, JETKVM_HID_INPUT_TOKEN_MACRO_COMPLETED,
                                400U));
    assert(report_log_has_key(0x19U));

    fake_usb_reset_log();
    assert(jetkvm_hid_input_submit_token_macro(slow, 3U, &run) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    uint32_t refused = 0U;
    assert(jetkvm_hid_input_submit_token_macro(slow, 3U, &refused) ==
           JETKVM_HID_INPUT_SUBMIT_BUSY);
    assert(jetkvm_hid_input_token_macro_state(run) ==
           JETKVM_HID_INPUT_TOKEN_MACRO_RUNNING);

    jetkvm_hid_input_cancel_token_macro(run);
    assert(wait_for_token_macro(run, JETKVM_HID_INPUT_TOKEN_MACRO_STOPPED,
                                100U));
    assert(wait_for_reports(2U, 100U));
    assert(fake_usb_report_at(1U).keys[0] == 0U);
    sleep_ms(350U);
    assert(!report_log_has_key(0x19U));

    /* A person's macro replaces the token's. The token's cancel, which is
     * late, leaves the person's macro alone. */
    fake_usb_reset_log();
    assert(jetkvm_hid_input_submit_token_macro(slow, 3U, &run) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    const jetkvm_hidrpc_macro_step_t person[] = {
        macro_step(0x1aU, 100U), macro_step(0x1bU, 5U), macro_step(0U, 5U),
    };
    assert(jetkvm_hid_input_submit_local_macro(person, 3U, true) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_token_macro(run, JETKVM_HID_INPUT_TOKEN_MACRO_STOPPED,
                                100U));
    jetkvm_hid_input_cancel_token_macro(run);
    assert(wait_for_macro_active(false, 400U));
    assert(report_log_has_key(0x1bU));
    assert(!report_log_has_key(0x19U));

    /* A person's key ends the token's macro: it is not complete. */
    fake_usb_reset_log();
    assert(jetkvm_hid_input_submit_token_macro(slow, 3U, &run) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    jetkvm_hidrpc_event_t keys = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT,
        .data.keyboard = {.keys = {0x1cU}},
    };
    assert(jetkvm_hid_input_submit_local_event(&keys) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_token_macro(run, JETKVM_HID_INPUT_TOKEN_MACRO_STOPPED,
                                100U));
    keys.data.keyboard = (jetkvm_hidrpc_keyboard_report_t){0};
    assert(jetkvm_hid_input_submit_local_event(&keys) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    sleep_ms(350U);
    assert(!report_log_has_key(0x19U));
}

/* A peer that connects passes the release barrier; the device-owned macro
 * stops there like a browser macro. */
static void test_generation_change_cancels_local_macro(void)
{
    const jetkvm_hidrpc_macro_step_t slow[] = {
        macro_step(0x13U, 500U), macro_step(0x14U, 5U),
    };
    fake_usb_reset_log();
    assert(jetkvm_hid_input_submit_local_macro(slow, 2U, false) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    assert(jetkvm_hid_input_set_active_generation(5U) == ESP_OK);
    assert(wait_for_macro_active(false, 100U));
    sleep_ms(550U);
    assert(!report_log_has_key(0x14U));
}

static void *change_generation(void *argument)
{
    uint32_t generation = *(const uint32_t *)argument;
    assert(jetkvm_hid_input_set_active_generation(generation) == ESP_OK);
    return NULL;
}

/* A step of a device-owned macro that the host does not take is not sent
 * after a peer connects, also when the host takes reports again. */
static void test_generation_change_stops_local_macro_retry(void)
{
    const jetkvm_hidrpc_macro_step_t steps[] = {macro_step(0x15U, 5U)};
    jetkvm_hid_input_stats_t before;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);
    fake_usb_reset_log();
    fake_usb_set_keyboard_report_result(ESP_ERR_TIMEOUT);
    assert(jetkvm_hid_input_submit_local_macro(steps, 1U, false) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    jetkvm_hid_input_stats_t stats = before;
    for (unsigned elapsed = 0U; elapsed < 50U &&
             stats.usb_report_retries == before.usb_report_retries;
         ++elapsed) {
        sleep_ms(1U);
        assert(jetkvm_hid_input_get_stats(&stats) == ESP_OK);
    }
    assert(stats.usb_report_retries > before.usb_report_retries);

    /* The call returns after the worker has left the retry loop, so it
     * runs on its own thread. */
    uint32_t generation = 6U;
    pthread_t thread;
    assert(pthread_create(&thread, NULL, change_generation, &generation) == 0);
    for (unsigned elapsed = 0U; elapsed < 50U &&
             snapshot().active_generation != generation;
         ++elapsed) {
        sleep_ms(1U);
    }
    assert(snapshot().active_generation == generation);
    /* The worker retries each millisecond. */
    sleep_ms(10U);
    fake_usb_set_keyboard_report_result(ESP_OK);
    assert(pthread_join(thread, NULL) == 0);
    assert(wait_for_macro_active(false, 100U));
    assert(!report_log_has_key(0x15U));
}

/* A browser cancel stops the retries of a device-owned macro step, also when
 * the host takes reports again before the worker handles the cancel. */
static void test_cancel_stops_local_macro_retry(void)
{
    const jetkvm_hidrpc_macro_step_t steps[] = {macro_step(0x16U, 5U)};
    jetkvm_hid_input_stats_t before;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);
    fake_usb_reset_log();
    fake_usb_set_keyboard_report_result(ESP_ERR_TIMEOUT);
    assert(jetkvm_hid_input_submit_local_macro(steps, 1U, false) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    jetkvm_hid_input_stats_t stats = before;
    for (unsigned elapsed = 0U; elapsed < 50U &&
             stats.usb_report_retries == before.usb_report_retries;
         ++elapsed) {
        sleep_ms(1U);
        assert(jetkvm_hid_input_get_stats(&stats) == ESP_OK);
    }
    assert(stats.usb_report_retries > before.usb_report_retries);

    const uint32_t generation = snapshot().active_generation;
    jetkvm_hidrpc_event_t cancel = {
        .type = JETKVM_HIDRPC_EVENT_CANCEL_KEYBOARD_MACRO_REPORT,
    };
    assert(jetkvm_hid_input_submit_event(generation, &cancel) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(snapshot().active_generation == generation);
    /* The worker retries each millisecond. */
    sleep_ms(10U);
    fake_usb_set_keyboard_report_result(ESP_OK);
    assert(wait_for_macro_active(false, 100U));
    assert(!report_log_has_key(0x16U));
}

static jetkvm_usb_hid_state_t usb_state(bool initialized, bool connected,
                                         bool mounted, bool suspended,
                                         bool wake_enabled)
{
    return (jetkvm_usb_hid_state_t) {
        .initialized = initialized,
        .connected = connected,
        .mounted = mounted,
        .suspended = suspended,
        .remote_wakeup_enabled = wake_enabled,
        .link_high_speed = connected,
    };
}

static bool wait_for_macro_failures(uint64_t count, unsigned timeout_ms)
{
    for (unsigned elapsed = 0; elapsed < timeout_ms; ++elapsed) {
        jetkvm_hid_input_stats_t stats;
        assert(jetkvm_hid_input_get_stats(&stats) == ESP_OK);
        if (stats.macro_failed >= count) {
            return true;
        }
        sleep_ms(1U);
    }
    return false;
}

static void test_detached_macro_fails_without_false_completion(
    uint64_t *last_revision)
{
    uint8_t wire[JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x04U, 20U);
    jetkvm_hid_input_stats_t before;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);

    fake_usb_set_state(usb_state(true, false, false, false, false));
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_macro(2U, 9U, wire, 1U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_failures(before.macro_failed + 1U, 100U));
    assert(wait_for_macro_active(false, 100U));

    jetkvm_hid_input_stats_t after;
    assert(jetkvm_hid_input_get_stats(&after) == ESP_OK);
    assert(after.macro_accepted == before.macro_accepted + 1U);
    assert(after.macro_failed == before.macro_failed + 1U);
    assert(after.macro_completed == before.macro_completed);
    assert(fake_usb_report_count() == 0U);
    jetkvm_hid_input_snapshot_t state = snapshot();
    assert(!state.macro_active);
    EXPECT_MACRO_EVENTS({ true, 9U }, { false, 9U });
    assert(state.macro_state_revision > *last_revision);
    *last_revision = state.macro_state_revision;

    fake_usb_set_state(usb_state(true, true, true, false, false));
}

static void expect_usb_state(jetkvm_usb_state_t expected)
{
    jetkvm_usb_state_t actual = JETKVM_USB_STATE_ADDRESSED;
    assert(jetkvm_hid_input_get_usb_state(&actual, NULL));
    assert(actual == expected);
}

static void expect_usb_configuration(bool emulation_enabled)
{
    jetkvm_usb_configuration_snapshot_t snapshot = {0};
    assert(jetkvm_hid_input_get_usb_configuration(&snapshot, NULL));
    assert(snapshot.vendor_id == 0x303a);
    assert(snapshot.product_id == 0x400c);
    assert(strcmp(snapshot.serial_number, "ESP32-P4") == 0);
    assert(strcmp(snapshot.manufacturer, "JetKVM") == 0);
    assert(strcmp(snapshot.product, "JetKVM USB Emulation Device") == 0);
    assert(snapshot.keyboard);
    assert(!snapshot.absolute_mouse);
    assert(snapshot.relative_mouse);
    assert(!snapshot.mass_storage);
    assert(!snapshot.serial_console);
    assert(!snapshot.audio);
    assert(!snapshot.microphone);
    assert(snapshot.camera);
    assert(snapshot.emulation_enabled == emulation_enabled);
}

static void test_usb_state_and_wake_adapter(void)
{
    unsigned attempts = fake_usb_wake_call_count();

    fake_usb_set_state(usb_state(false, false, false, false, false));
    expect_usb_state(JETKVM_USB_STATE_NOT_ATTACHED);
    expect_usb_configuration(false);
    assert(!jetkvm_hid_input_get_usb_configuration(NULL, NULL));
    /* The input bridge remains initialized across a user-requested target
     * USB shutdown, so wake is supported but detached: a compatible no-op. */
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_NOOP);
    assert(fake_usb_wake_call_count() == attempts);

    fake_usb_set_state(usb_state(true, false, false, false, false));
    expect_usb_state(JETKVM_USB_STATE_NOT_ATTACHED);
    expect_usb_configuration(true);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_NOOP);
    assert(fake_usb_wake_call_count() == attempts);

    fake_usb_set_state(usb_state(true, true, false, false, false));
    expect_usb_state(JETKVM_USB_STATE_ATTACHED);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_NOOP);
    assert(fake_usb_wake_call_count() == attempts);

    fake_usb_set_state(usb_state(true, true, true, false, false));
    expect_usb_state(JETKVM_USB_STATE_CONFIGURED);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_NOOP);
    assert(fake_usb_wake_call_count() == attempts);

    fake_usb_set_state(usb_state(true, true, true, true, false));
    expect_usb_state(JETKVM_USB_STATE_SUSPENDED);
    assert(jetkvm_hid_input_wake_host(NULL) ==
           JETKVM_USB_WAKE_NOT_ENABLED);
    assert(fake_usb_wake_call_count() == attempts);

    fake_usb_set_state(usb_state(true, true, true, true, true));
    fake_usb_set_wake_result(ESP_OK);
    assert(jetkvm_hid_input_wake_host(NULL) ==
           JETKVM_USB_WAKE_SUCCEEDED);
    assert(fake_usb_wake_call_count() == ++attempts);

    fake_usb_set_wake_result(ESP_ERR_TIMEOUT);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_BUSY);
    assert(fake_usb_wake_call_count() == ++attempts);

    fake_usb_set_wake_result(ESP_FAIL);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_FAILED);
    assert(fake_usb_wake_call_count() == ++attempts);

    fake_usb_set_wake_result(ESP_OK);
    fake_usb_set_state(usb_state(true, true, true, false, false));
}

static void hold_local_keys(uint8_t modifier, uint8_t key)
{
    const jetkvm_hidrpc_event_t keys = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT,
        .data.keyboard = {.modifier = modifier, .keys = {key}},
    };
    fake_usb_reset_log();
    assert(jetkvm_hid_input_submit_local_event(&keys) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    fake_usb_reset_log();
}

static void expect_shift_tap_over(uint8_t modifier, uint8_t key)
{
    assert(wait_for_reports(2U, 1000U));
    sleep_ms(20U);
    assert(fake_usb_report_count() == 2U);
    const fake_keyboard_report_t pressed = fake_usb_report_at(0U);
    const fake_keyboard_report_t released = fake_usb_report_at(1U);
    assert(pressed.modifier == (modifier | 0x02U));
    assert(pressed.keys[0] == key);
    assert(released.modifier == modifier);
    assert(released.keys[0] == key);
}

static void test_wake_taps_shift_and_keeps_held_keys(void)
{
    fake_usb_set_state(usb_state(true, true, true, false, false));
    hold_local_keys(0x01U, 0x04U);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_NOOP);
    expect_shift_tap_over(0x01U, 0x04U);

    hold_local_keys(0x02U, 0x04U);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_NOOP);
    sleep_ms(50U);
    assert(fake_usb_report_count() == 0U);

    hold_local_keys(0U, 0U);
    const jetkvm_hidrpc_event_t shift_down = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT,
        .data.keyboard = {.modifier = 0x02U},
    };
    fake_usb_hold_keyboard_reports(true);
    assert(jetkvm_hid_input_submit_local_event(&shift_down) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    sleep_ms(10U);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_NOOP);
    fake_usb_hold_keyboard_reports(false);
    assert(wait_for_reports(1U, 100U));
    sleep_ms(50U);
    assert(fake_usb_report_count() == 1U);
    assert(fake_usb_report_at(0U).modifier == 0x02U);

    hold_local_keys(0U, 0U);
    fake_usb_set_state(usb_state(true, true, true, true, true));
    fake_usb_set_wake_resumes(true);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_SUCCEEDED);
    expect_shift_tap_over(0U, 0U);
    fake_usb_set_wake_resumes(false);

    fake_usb_reset_log();
    fake_usb_set_state(usb_state(true, true, true, true, true));
    const int64_t asked_at = esp_timer_get_time();
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_SUCCEEDED);
    assert(esp_timer_get_time() - asked_at < 7000000);
    sleep_ms(50U);
    assert(fake_usb_report_count() == 0U);

    fake_usb_set_state(usb_state(true, true, true, true, false));
    assert(jetkvm_hid_input_wake_host(NULL) ==
           JETKVM_USB_WAKE_NOT_ENABLED);
    fake_usb_set_state(usb_state(true, true, false, false, false));
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_NOOP);
    sleep_ms(50U);
    assert(fake_usb_report_count() == 0U);

    fake_usb_set_state(usb_state(true, true, true, false, false));
}

static void test_unreliable_movement_buttons(void)
{
    for (unsigned relative = 0; relative < 2; ++relative) {
        size_t start = fake_usb_mouse_count();
        jetkvm_hidrpc_event_t event = {.type = relative ?
            JETKVM_HIDRPC_EVENT_REL_MOUSE_REPORT : JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT};
        if (relative) event.data.rel_mouse.buttons = 1;
        else event.data.abs_mouse.buttons = 1;
        assert(jetkvm_hid_input_submit_event(1, &event) == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
        /* Old unpressed movement cannot interrupt the reliable drag. */
        if (relative) event.data.rel_mouse.buttons = 0;
        else event.data.abs_mouse.buttons = 0;
        assert(jetkvm_hid_input_submit_movement(1, &event) == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
        assert(jetkvm_hid_input_submit_event(1, &event) == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
        /* Delayed pressed movement cannot undo the reliable release. */
        if (relative) event.data.rel_mouse.buttons = 1;
        else event.data.abs_mouse.buttons = 1;
        assert(jetkvm_hid_input_submit_movement(1, &event) == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
        for (unsigned i = 0; i < 200 && fake_usb_mouse_count() < start + 4; ++i) sleep_ms(1);
        assert(fake_usb_mouse_count() == start + 4);
        assert(fake_usb_mouse_at(start).buttons == 1);
        assert(fake_usb_mouse_at(start + 1).buttons == 1);
        assert(fake_usb_mouse_at(start + 2).buttons == 0);
        assert(fake_usb_mouse_at(start + 3).buttons == 0);
        assert(jetkvm_hid_input_submit_movement(2, &event) == JETKVM_HID_INPUT_SUBMIT_STALE_GENERATION);
    }
    size_t count = fake_usb_mouse_count();
    jetkvm_hidrpc_event_t mouse = {.type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT,
        .data.abs_mouse = {.buttons = 1}};
    assert(jetkvm_hid_input_submit_event(1, &mouse) == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    for (unsigned i = 0; i < 200 && fake_usb_mouse_count() < count + 1; ++i) sleep_ms(1);
    assert(fake_usb_mouse_at(count).buttons == 1);
    unsigned releases = fake_usb_release_all_count();
    fake_queue_fail_next_send();
    mouse.data.abs_mouse.buttons = 0;
    assert(jetkvm_hid_input_submit_event(1, &mouse) == JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL);
    for (unsigned i = 0; i < 200 && fake_usb_release_all_count() == releases; ++i) sleep_ms(1);
    assert(fake_usb_release_all_count() > releases);
    mouse.data.abs_mouse.buttons = 1;
    assert(jetkvm_hid_input_submit_movement(1, &mouse) == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    for (unsigned i = 0; i < 200 && fake_usb_mouse_count() < count + 2; ++i) sleep_ms(1);
    assert(fake_usb_mouse_at(count + 1).buttons == 0);
    jetkvm_hidrpc_event_t key = {.type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT};
    assert(jetkvm_hid_input_submit_movement(1, &key) == JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED);
}

static void move_mouse_that_fails(unsigned moves)
{
    jetkvm_hid_input_stats_t before;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);
    for (unsigned i = 0; i < moves; ++i) {
        jetkvm_hidrpc_event_t move = {
            .type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT,
            .data.abs_mouse = {.x = (int32_t)i},
        };
        assert(jetkvm_hid_input_submit_event(1U, &move) ==
               JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    }
    for (unsigned elapsed = 0; elapsed < 1000U; ++elapsed) {
        jetkvm_hid_input_stats_t now;
        assert(jetkvm_hid_input_get_stats(&now) == ESP_OK);
        if (now.usb_errors == before.usb_errors + moves) {
            return;
        }
        sleep_ms(1U);
    }
    assert(!"the worker did not give the reports up");
}

static void test_unread_mouse_report_gets_no_retry(void)
{
    jetkvm_hid_input_stats_t before;
    jetkvm_hid_input_stats_t after;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);
    fake_usb_set_absolute_mouse_result(ESP_ERR_NOT_FINISHED);
    move_mouse_that_fails(3U);
    assert(jetkvm_hid_input_get_stats(&after) == ESP_OK);
    assert(after.usb_report_retries == before.usb_report_retries);

    fake_usb_set_absolute_mouse_result(ESP_ERR_TIMEOUT);
    move_mouse_that_fails(3U);
    assert(jetkvm_hid_input_get_stats(&after) == ESP_OK);
    assert(after.usb_report_retries == before.usb_report_retries + 3U);
    fake_usb_set_absolute_mouse_result(ESP_OK);
}

static atomic_uint s_recoveries;
static atomic_uint s_recovery_timeouts;

static void count_recovery(unsigned consecutive_timeouts, void *ctx)
{
    (void)ctx;
    atomic_store(&s_recovery_timeouts, consecutive_timeouts);
    atomic_fetch_add(&s_recoveries, 1U);
}

/* Presses a key that the fake host does not take, and waits until the worker
 * has given the report up, which takes its 100 ms deadline. */
static void press_key_that_times_out(void)
{
    jetkvm_hid_input_stats_t before;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);
    submit_key(0x04U, true);
    for (unsigned elapsed = 0; elapsed < 1000U; ++elapsed) {
        jetkvm_hid_input_stats_t now;
        assert(jetkvm_hid_input_get_stats(&now) == ESP_OK);
        if (now.usb_errors > before.usb_errors) {
            return;
        }
        sleep_ms(1U);
    }
    assert(!"the worker did not give the report up");
}

/* The recovery is for a host that stops reading the keyboard while USB stays
 * configured. Three reports in a row that time out show that, but only when
 * TinyUSB's task has handled every event of the bus: while it has not, a
 * report can wait for this device. */
static void test_write_recovery_counts_timeouts_of_the_host_only(void)
{
    assert(jetkvm_hid_input_set_write_recovery_handler(count_recovery, NULL) ==
           ESP_OK);
    fake_usb_set_state(usb_state(true, true, true, false, false));

    /* TinyUSB's task is behind: no number of timeouts is a recovery. */
    fake_usb_set_bus_events_waiting(true);
    fake_usb_set_keypress_result(ESP_ERR_TIMEOUT);
    for (unsigned i = 0; i < 5U; ++i) {
        press_key_that_times_out();
    }
    assert(atomic_load(&s_recoveries) == 0U);

    /* It has caught up and the host still takes nothing: two timeouts are
     * not enough, and a report that the host takes ends the streak. */
    fake_usb_set_bus_events_waiting(false);
    press_key_that_times_out();
    press_key_that_times_out();
    fake_usb_set_keypress_result(ESP_OK);
    size_t reports = fake_usb_report_count();
    submit_key(0x04U, false);
    assert(wait_for_reports(reports + 1U, 100U));
    fake_usb_set_keypress_result(ESP_ERR_TIMEOUT);
    press_key_that_times_out();
    press_key_that_times_out();
    assert(atomic_load(&s_recoveries) == 0U);

    /* A timeout while TinyUSB's task is behind neither counts nor ends the
     * streak; the third timeout of the host asks for the recovery. */
    fake_usb_set_bus_events_waiting(true);
    press_key_that_times_out();
    assert(atomic_load(&s_recoveries) == 0U);
    fake_usb_set_bus_events_waiting(false);
    press_key_that_times_out();
    assert(atomic_load(&s_recoveries) == 1U);
    assert(atomic_load(&s_recovery_timeouts) == 3U);

    fake_usb_set_keypress_result(ESP_OK);
    reports = fake_usb_report_count();
    submit_key(0x04U, false);
    assert(wait_for_reports(reports + 1U, 100U));
    assert(jetkvm_hid_input_set_write_recovery_handler(NULL, NULL) == ESP_OK);
}

#define TEXT_GENERATION 20U

typedef struct {
    uint8_t modifier;
    uint8_t key;
} expected_report_t;

static void expect_reports(size_t from, const expected_report_t *expected,
                           size_t count)
{
    assert(wait_for_reports(from + count, 2000U));
    for (size_t i = 0U; i < count; ++i) {
        fake_keyboard_report_t report = fake_usb_report_at(from + i);
        if (report.modifier != expected[i].modifier ||
            report.keys[0] != expected[i].key) {
            fprintf(stderr, "report %zu: %02x/%02x, expected %02x/%02x\n",
                    from + i, report.modifier, report.keys[0],
                    expected[i].modifier, expected[i].key);
        }
        assert(report.modifier == expected[i].modifier);
        assert(report.keys[0] == expected[i].key);
        assert(report.keys[1] == 0U);
    }
}

#define EXPECT_REPORTS(from, ...)                                          \
    do {                                                                   \
        const expected_report_t expected_reports[] = { __VA_ARGS__ };      \
        expect_reports(from, expected_reports,                             \
                       sizeof(expected_reports) /                          \
                           sizeof(expected_reports[0]));                   \
    } while (0)

static jetkvm_hid_input_submit_result_t submit_text(
    uint8_t flags, uint8_t run, uint16_t delay_ms, const char *text)
{
    jetkvm_hidrpc_event_t event = {
        .type = JETKVM_HIDRPC_EVENT_TYPE_TEXT,
        .data.type_text = {
            .paste = (flags & JETKVM_HIDRPC_TYPE_TEXT_PASTE) != 0U,
            .first = (flags & JETKVM_HIDRPC_TYPE_TEXT_FIRST) != 0U,
            .last = (flags & JETKVM_HIDRPC_TYPE_TEXT_LAST) != 0U,
            .run = run,
            .delay_ms = delay_ms,
            .text = (const uint8_t *)text,
            .text_size = strlen(text),
        },
    };
    return jetkvm_hid_input_submit_event(TEXT_GENERATION, &event);
}

#define PASTE JETKVM_HIDRPC_TYPE_TEXT_PASTE
#define FIRST JETKVM_HIDRPC_TYPE_TEXT_FIRST
#define LAST JETKVM_HIDRPC_TYPE_TEXT_LAST

static void submit_keyboard(uint8_t modifier, uint8_t key)
{
    jetkvm_hidrpc_event_t event = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT,
        .data.keyboard = {.modifier = modifier, .keys = {key}},
    };
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION, &event) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
}

static void start_text_tests(void)
{
    assert(jetkvm_hid_input_set_active_generation(TEXT_GENERATION) ==
           ESP_OK);
    sleep_ms(20U);
}

static void test_type_text_uses_the_layout(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("de-DE"));
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(0U, 0U, 1U, "Ze\xcc\x81\r\n\xe2\x82\xac") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_REPORTS(0U,
                   { 0x02U, 0x1cU }, { 0U, 0U },
                   { 0U, 0x2eU }, { 0U, 0U }, { 0U, 0x08U }, { 0U, 0U },
                   { 0U, 0x28U }, { 0U, 0U },
                   { 0x40U, 0x08U }, { 0U, 0U });
    submit_keyboard(0U, 0x05U);
    EXPECT_REPORTS(10U, { 0U, 0x05U });
    submit_keyboard(0U, 0U);
    assert(wait_for_reports(12U, 100U));
    assert(jetkvm_hid_input_read_macro_events(&s_event_cursor, NULL, 0U) ==
           0U);
    assert(s_event_cursor == snapshot().macro_event_sequence);
}

static void test_type_text_keeps_held_modifiers_and_key_order(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    submit_keyboard(0x01U, 0U);
    assert(submit_text(0U, 0U, 30U, "a\xc3\xa4" "A") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    submit_keyboard(0U, 0x05U);
    EXPECT_REPORTS(0U,
                   { 0x01U, 0U },
                   { 0x01U, 0x04U }, { 0x01U, 0U },
                   { 0x03U, 0x04U }, { 0x01U, 0U },
                   { 0U, 0x05U });
    fake_keyboard_report_t press = fake_usb_report_at(1U);
    fake_keyboard_report_t release = fake_usb_report_at(2U);
    fake_keyboard_report_t next = fake_usb_report_at(3U);
    assert(release.timestamp_us - press.timestamp_us >= 20000);
    assert(next.timestamp_us - release.timestamp_us >= 30000);
    submit_keyboard(0U, 0U);
    assert(wait_for_reports(7U, 100U));
}

static void test_wake_taps_shift_after_typed_text(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    assert(submit_text(0U, 0U, 30U, "ab") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(jetkvm_hid_input_wake_host(NULL) == JETKVM_USB_WAKE_NOOP);
    EXPECT_REPORTS(0U,
                   { 0U, 0x04U }, { 0U, 0U },
                   { 0U, 0x05U }, { 0U, 0U },
                   { 0x02U, 0U }, { 0U, 0U });
}

static void test_mouse_passes_typed_text(void)
{
    char text[31];
    memset(text, '1', 30U);
    text[30] = '\0';
    fake_usb_reset_log();
    assert(submit_text(0U, 0U, 1U, text) == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    for (uint8_t i = 0U; i < 20U; ++i) {
        submit_keyboard(0U, (uint8_t)(0x04U + i));
    }
    size_t mice = fake_usb_mouse_count();
    jetkvm_hidrpc_event_t mouse = {
        .type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT,
        .data.abs_mouse = { .x = 100 },
    };
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION, &mouse) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    for (unsigned i = 0U; i < 100U && fake_usb_mouse_count() == mice; ++i) {
        sleep_ms(1U);
    }
    assert(fake_usb_mouse_count() == mice + 1U);
    assert(fake_usb_report_count() < 60U);
    assert(wait_for_reports(80U, 3000U));
    for (size_t i = 0U; i < 60U; ++i) {
        assert(fake_usb_report_at(i).keys[0] == (i % 2U == 0U ? 0x1eU : 0U));
    }
    for (size_t i = 0U; i < 20U; ++i) {
        assert(fake_usb_report_at(60U + i).keys[0] == 0x04U + i);
    }
    submit_keyboard(0U, 0U);
    assert(wait_for_reports(81U, 100U));
}

static void test_type_text_waits_for_a_macro(void)
{
    uint8_t wire[2U * JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x06U, 40U);
    encode_step(wire + JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE, 0U, 0U, 1U);
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_macro(TEXT_GENERATION, 3U, wire, 2U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_active(true, 100U));
    assert(submit_text(0U, 0U, 1U, "b") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_REPORTS(0U, { 0U, 0x06U }, { 0U, 0U }, { 0U, 0x05U }, { 0U, 0U });
    EXPECT_MACRO_EVENTS({ true, 3U }, { false, 3U });
}

static void test_paste_in_one_piece(void)
{
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST | LAST, 5U, 1U, "ab\n") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_REPORTS(0U, { 0U, 0x04U }, { 0U, 0U }, { 0U, 0x05U }, { 0U, 0U },
                   { 0U, 0x28U }, { 0U, 0U });
    assert(wait_for_macro_active(false, 200U));
    EXPECT_MACRO_EVENTS({ true, 5U }, { false, 5U });
}

static void test_paste_pieces_of_its_run(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("fr-FR"));
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST, 6U, 1U, "q") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(submit_text(PASTE, 7U, 1U, "x") ==
           JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED);
    assert(submit_text(PASTE, 6U, 1U, "e") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_REPORTS(0U, { 0U, 0x04U }, { 0U, 0U });
    sleep_ms(30U);
    assert(snapshot().macro_active && snapshot().macro_run == 6U);
    assert(fake_usb_report_count() == 2U);
    assert(submit_text(PASTE, 6U, 1U, "\xcc\x82\r") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(submit_text(PASTE | LAST, 6U, 1U, "\nc") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_active(false, 500U));
    assert(submit_text(PASTE, 6U, 1U, "y") ==
           JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED);
    EXPECT_MACRO_EVENTS({ true, 6U }, { false, 6U });
    EXPECT_REPORTS(2U, { 0U, 0x2fU }, { 0U, 0U }, { 0U, 0x08U }, { 0U, 0U },
                   { 0U, 0x28U }, { 0U, 0U }, { 0U, 0x06U }, { 0U, 0U });
    assert(fake_usb_report_count() == 10U);
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
}

static void test_cancel_stops_a_paste(void)
{
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST, 8U, 500U, "aaaa") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    jetkvm_hidrpc_event_t cancel = {
        .type = JETKVM_HIDRPC_EVENT_CANCEL_KEYBOARD_MACRO_REPORT,
    };
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION, &cancel) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_active(false, 100U));
    EXPECT_MACRO_EVENTS({ true, 8U }, { false, 8U });
    assert(submit_text(PASTE | LAST, 8U, 1U, "b") ==
           JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED);
    sleep_ms(30U);
    assert(fake_usb_report_count() == 3U);
}

static void test_paste_overflow_cancels_it(void)
{
    static char piece[JETKVM_HID_INPUT_PASTE_MAX_BYTES / 4U + 1U];
    memset(piece, 'a', sizeof(piece) - 1U);
    jetkvm_hid_input_stats_t before;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST, 9U, 1000U, "b") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    for (unsigned i = 0U; i < 3U; ++i) {
        assert(submit_text(PASTE, 9U, 1000U, piece) ==
               JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    }
    piece[sizeof(piece) - 2U] = '\0';
    assert(submit_text(PASTE, 9U, 1000U, piece) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_active(true, 100U));
    assert(submit_text(PASTE, 9U, 1000U, "a") ==
           JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL);
    assert(wait_for_macro_active(false, 100U));
    EXPECT_MACRO_EVENTS({ true, 9U }, { false, 9U });
    jetkvm_hid_input_stats_t after;
    assert(jetkvm_hid_input_get_stats(&after) == ESP_OK);
    assert(after.paste_overflows == before.paste_overflows + 1U);
    assert(submit_text(PASTE | LAST, 9U, 1U, "") ==
           JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED);
}

static void test_paste_replaces_a_macro_and_a_paste(void)
{
    uint8_t wire[JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x06U, 1000U);
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_macro(TEXT_GENERATION, 3U, wire, 1U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_active(true, 100U));
    assert(submit_text(PASTE | FIRST, 4U, 1000U, "1") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(4U, 100U));
    assert(submit_text(PASTE | FIRST | LAST, 5U, 1U, "b") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(submit_text(PASTE | LAST, 4U, 1U, "c") ==
           JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED);
    EXPECT_MACRO_EVENTS({ true, 3U }, { false, 3U }, { true, 4U },
                        { false, 4U }, { true, 5U }, { false, 5U });
    EXPECT_REPORTS(0U, { 0U, 0x06U }, { 0U, 0U }, { 0U, 0x1eU }, { 0U, 0U },
                   { 0U, 0U }, { 0U, 0x05U }, { 0U, 0U });
}

static void test_paste_waits_for_a_busy_mailbox(void)
{
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST, 8U, 1000U, "1") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    fake_semaphore_busy_next_take(5U);
    assert(submit_text(PASTE | FIRST | LAST, 9U, 1U, "2") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_MACRO_EVENTS({ true, 8U }, { false, 8U }, { true, 9U },
                        { false, 9U });
    EXPECT_REPORTS(0U, { 0U, 0x1eU }, { 0U, 0U }, { 0U, 0U }, { 0U, 0x1fU },
                   { 0U, 0U });
}

static void expect_typing_stopped_at(size_t stop)
{
    assert(stop < 60U && stop % 2U == 0U);
    for (size_t i = 0U; i < stop; ++i) {
        assert(fake_usb_report_at(i).keys[0] == (i % 2U == 0U ? 0x1eU : 0U));
    }
}

static size_t first_report_of(uint8_t key)
{
    size_t count = fake_usb_report_count();
    for (size_t i = 0U; i < count; ++i) {
        if (fake_usb_report_at(i).keys[0] == key) {
            return i;
        }
    }
    return count;
}

static void test_cancel_stops_typed_text(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    assert(submit_text(0U, 0U, 20U, "111111111111111111111111111111") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 200U));
    assert(submit_text(0U, 0U, 1U, "2") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    submit_keyboard(0U, 0x04U);
    submit_keyboard(0U, 0U);
    jetkvm_hidrpc_event_t cancel = {
        .type = JETKVM_HIDRPC_EVENT_CANCEL_KEYBOARD_MACRO_REPORT,
    };
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION, &cancel) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(4U, 200U));
    sleep_ms(100U);
    size_t count = fake_usb_report_count();
    size_t keys = first_report_of(0x04U);
    expect_typing_stopped_at(keys);
    assert(keys + 2U == count);
    EXPECT_REPORTS(keys, { 0U, 0x04U }, { 0U, 0U });
    assert(first_report_of(0x1fU) == count);
}

static void test_paste_waits_for_earlier_typed_text(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(0U, 0U, 20U, "111") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 200U));
    assert(submit_text(PASTE | FIRST | LAST, 21U, 1U, "2") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(submit_text(0U, 0U, 1U, "3") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_MACRO_EVENTS({ true, 21U }, { false, 21U });
    EXPECT_REPORTS(0U, { 0U, 0x1eU }, { 0U, 0U }, { 0U, 0x1eU }, { 0U, 0U },
                   { 0U, 0x1eU }, { 0U, 0U }, { 0U, 0x1fU }, { 0U, 0U },
                   { 0U, 0x20U }, { 0U, 0U });
    sleep_ms(50U);
    assert(fake_usb_report_count() == 10U);
}

static void test_paste_ignores_held_modifiers(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    skip_macro_events();
    submit_keyboard(0x01U, 0U);
    assert(wait_for_reports(1U, 100U));
    assert(submit_text(PASTE | FIRST | LAST, 37U, 1U, "c") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_MACRO_EVENTS({ true, 37U }, { false, 37U });
    EXPECT_REPORTS(0U, { 0x01U, 0U }, { 0U, 0x06U }, { 0U, 0U });
    submit_keyboard(0U, 0U);
    assert(wait_for_reports(4U, 100U));
}

static void test_keys_wait_behind_a_paste(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(0U, 0U, 30U, "11") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    assert(submit_text(PASTE | FIRST | LAST, 38U, 30U, "22") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    submit_keyboard(0U, 0x05U);
    assert(wait_for_macro_active(true, 300U));
    submit_keyboard(0U, 0x06U);
    EXPECT_MACRO_EVENTS({ true, 38U }, { false, 38U });
    EXPECT_REPORTS(0U, { 0U, 0x1eU }, { 0U, 0U }, { 0U, 0x1eU }, { 0U, 0U },
                   { 0U, 0x1fU }, { 0U, 0U }, { 0U, 0x1fU }, { 0U, 0U },
                   { 0U, 0x05U }, { 0U, 0x06U });
    submit_keyboard(0U, 0U);
    assert(wait_for_reports(11U, 100U));
}

static void test_paste_waits_for_earlier_keys(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(0U, 0U, 30U, "11") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    submit_keyboard(0U, 0x05U);
    submit_keyboard(0U, 0U);
    submit_keyboard(0U, 0x06U);
    submit_keyboard(0U, 0U);
    assert(submit_text(PASTE | FIRST | LAST, 39U, 30U, "22") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_MACRO_EVENTS({ true, 39U }, { false, 39U });
    EXPECT_REPORTS(0U, { 0U, 0x1eU }, { 0U, 0U }, { 0U, 0x1eU }, { 0U, 0U },
                   { 0U, 0x05U }, { 0U, 0U }, { 0U, 0x06U }, { 0U, 0U },
                   { 0U, 0x1fU }, { 0U, 0U }, { 0U, 0x1fU }, { 0U, 0U });
}

static void test_paste_reuses_the_buffer_it_replaces(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    skip_macro_events();
    fake_paste_buffer_limit(1U);
    assert(submit_text(PASTE | FIRST, 22U, 1000U, "1") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    assert(submit_text(PASTE | FIRST | LAST, 23U, 1U, "2") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_MACRO_EVENTS({ true, 22U }, { false, 22U }, { true, 23U },
                        { false, 23U });
    EXPECT_REPORTS(0U, { 0U, 0x1eU }, { 0U, 0U }, { 0U, 0U }, { 0U, 0x1fU },
                   { 0U, 0U });
    fake_paste_buffer_limit(0U);
    for (unsigned elapsed = 0U; fake_paste_buffers() != 0U && elapsed < 100U;
         ++elapsed) {
        sleep_ms(1U);
    }
    assert(fake_paste_buffers() == 0U);
}

static void test_refused_paste_keeps_a_macro_and_typed_text(void)
{
    uint8_t wire[2U * JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x06U, 40U);
    encode_step(wire + JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE, 0U, 0U, 1U);
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    skip_macro_events();
    fake_usb_hold_keyboard_reports(true);
    assert(submit_macro(TEXT_GENERATION, 3U, wire, 2U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_macro_active(true, 100U));
    assert(submit_text(0U, 0U, 1U, "b") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    fake_paste_buffer_fail(true);
    assert(submit_text(PASTE | FIRST | LAST, 30U, 1U, "2") ==
           JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL);
    fake_paste_buffer_fail(false);
    fake_usb_hold_keyboard_reports(false);
    EXPECT_MACRO_EVENTS({ true, 3U }, { false, 30U }, { false, 3U });
    EXPECT_REPORTS(0U, { 0U, 0x06U }, { 0U, 0U }, { 0U, 0x05U }, { 0U, 0U });
}

static void test_refused_macro_ends_its_run(void)
{
    uint8_t wire[JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0U, 1U);
    skip_macro_events();
    fake_semaphore_busy_next_take(5U);
    assert(submit_macro(TEXT_GENERATION, 31U, wire, 1U) ==
           JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE);
    EXPECT_MACRO_EVENTS({ false, 31U });
}

static void test_paste_without_usb_ends_its_run(void)
{
    uint8_t wire[JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0U, 1U);
    jetkvm_hidrpc_event_t stale_paste = {
        .type = JETKVM_HIDRPC_EVENT_TYPE_TEXT,
        .data.type_text = {
            .paste = true,
            .first = true,
            .last = true,
            .run = 34U,
            .delay_ms = 1U,
            .text = (const uint8_t *)"1",
            .text_size = 1U,
        },
    };
    skip_macro_events();
    assert(jetkvm_hid_input_set_usb_available(false) == ESP_OK);
    assert(submit_macro(TEXT_GENERATION - 1U, 33U, wire, 1U) ==
           JETKVM_HID_INPUT_SUBMIT_NOT_READY);
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION - 1U,
                                         &stale_paste) ==
           JETKVM_HID_INPUT_SUBMIT_NOT_READY);
    assert(submit_text(PASTE | FIRST | LAST, 32U, 1U, "1") ==
           JETKVM_HID_INPUT_SUBMIT_NOT_READY);
    assert(jetkvm_hid_input_set_usb_available(true) == ESP_OK);
    EXPECT_MACRO_EVENTS({ false, 32U });
}

static void test_stopped_text_keeps_held_modifiers(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    submit_keyboard(0x01U, 0U);
    assert(submit_text(0U, 0U, 20U, "1111111111") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(3U, 200U));
    jetkvm_hidrpc_event_t cancel = {
        .type = JETKVM_HIDRPC_EVENT_CANCEL_KEYBOARD_MACRO_REPORT,
    };
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION, &cancel) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    sleep_ms(60U);
    size_t count = fake_usb_report_count();
    for (size_t i = 0U; i < count; ++i) {
        assert(fake_usb_report_at(i).modifier == 0x01U);
    }
    assert(fake_usb_report_at(count - 1U).keys[0] == 0U);
    submit_keyboard(0U, 0U);
    assert(wait_for_reports(count + 1U, 100U));
}

static void test_stopped_text_keeps_a_pending_release(void)
{
    uint8_t wire[2U * JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x06U, 40U);
    encode_step(wire + JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE, 0U, 0U, 1U);
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    assert(submit_macro(TEXT_GENERATION, 35U, wire, 2U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    assert(submit_text(0U, 0U, 1U, "1") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    fake_usb_set_keyboard_report_result(ESP_ERR_TIMEOUT);
    fake_usb_set_release_all_result(ESP_ERR_TIMEOUT);
    jetkvm_hid_input_stats_t stats = {0};
    for (unsigned elapsed = 0U; elapsed < 500U && !stats.release_pending;
         ++elapsed) {
        sleep_ms(1U);
        assert(jetkvm_hid_input_get_stats(&stats) == ESP_OK);
    }
    assert(stats.release_pending);
    fake_usb_set_keyboard_report_result(ESP_OK);
    jetkvm_hidrpc_event_t cancel = {
        .type = JETKVM_HIDRPC_EVENT_CANCEL_KEYBOARD_MACRO_REPORT,
    };
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION, &cancel) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    sleep_ms(20U);
    unsigned releases = fake_usb_release_all_count();
    fake_usb_set_release_all_result(ESP_OK);
    for (unsigned elapsed = 0U;
         elapsed < 300U && fake_usb_release_all_count() == releases;
         ++elapsed) {
        sleep_ms(1U);
    }
    assert(fake_usb_release_all_count() > releases);
    skip_macro_events();
}

static void test_cancelled_macro_keeps_a_pending_release(void)
{
    uint8_t wire[2U * JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE];
    encode_step(wire, 0U, 0x06U, 400U);
    encode_step(wire + JETKVM_HIDRPC_MACRO_STEP_WIRE_SIZE, 0U, 0U, 1U);
    fake_usb_reset_log();
    assert(submit_macro(TEXT_GENERATION, 36U, wire, 2U) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    size_t mice = fake_usb_mouse_count();
    jetkvm_hidrpc_event_t mouse = {
        .type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT,
        .data.abs_mouse = {.buttons = 1},
    };
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION, &mouse) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    for (unsigned elapsed = 0U;
         elapsed < 200U && fake_usb_mouse_count() == mice; ++elapsed) {
        sleep_ms(1U);
    }
    assert(wait_for_macro_active(true, 10U));
    fake_usb_set_release_all_result(ESP_ERR_TIMEOUT);
    fake_queue_fail_next_send();
    mouse.data.abs_mouse.buttons = 0;
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION, &mouse) ==
           JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL);
    assert(wait_for_macro_active(false, 100U));
    sleep_ms(20U);
    unsigned releases = fake_usb_release_all_count();
    fake_usb_set_release_all_result(ESP_OK);
    for (unsigned elapsed = 0U;
         elapsed < 300U && fake_usb_release_all_count() == releases;
         ++elapsed) {
        sleep_ms(1U);
    }
    assert(fake_usb_release_all_count() > releases);
    skip_macro_events();
}

static void test_cancel_stops_a_typed_key_retry(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    jetkvm_hid_input_stats_t before;
    assert(jetkvm_hid_input_get_stats(&before) == ESP_OK);
    fake_usb_reset_log();
    fake_usb_set_keyboard_report_result(ESP_ERR_TIMEOUT);
    assert(submit_text(0U, 0U, 1U, "q") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    jetkvm_hid_input_stats_t stats = before;
    for (unsigned elapsed = 0U; elapsed < 50U &&
             stats.usb_report_retries == before.usb_report_retries;
         ++elapsed) {
        sleep_ms(1U);
        assert(jetkvm_hid_input_get_stats(&stats) == ESP_OK);
    }
    assert(stats.usb_report_retries > before.usb_report_retries);
    jetkvm_hidrpc_event_t cancel = {
        .type = JETKVM_HIDRPC_EVENT_CANCEL_KEYBOARD_MACRO_REPORT,
    };
    assert(jetkvm_hid_input_submit_event(TEXT_GENERATION, &cancel) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    sleep_ms(10U);
    fake_usb_set_keyboard_report_result(ESP_OK);
    sleep_ms(50U);
    assert(!report_log_has_key(0x14U));
}

static void test_a_run_keeps_its_layout(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("de-DE"));
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST, 24U, 1U, "-") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    assert(submit_text(PASTE | LAST, 24U, 1U, "-") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_REPORTS(0U, { 0U, 0x38U }, { 0U, 0U }, { 0U, 0x38U }, { 0U, 0U });
    EXPECT_MACRO_EVENTS({ true, 24U }, { false, 24U });

    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("de-DE"));
    fake_usb_reset_log();
    assert(submit_text(0U, 0U, 40U, "--") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    EXPECT_REPORTS(0U, { 0U, 0x38U }, { 0U, 0U }, { 0U, 0x38U }, { 0U, 0U });
    fake_usb_reset_log();
    assert(submit_text(0U, 0U, 1U, "-") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_REPORTS(0U, { 0U, 0x2dU }, { 0U, 0U });
}

static void test_type_text_composes_deprecated_marks(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("de-DE"));
    fake_usb_reset_log();
    assert(submit_text(0U, 0U, 1U, "e\xcd\x81") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_REPORTS(0U, { 0U, 0x2eU }, { 0U, 0U }, { 0U, 0x08U }, { 0U, 0U });
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
}

static void submit_deferred_keys(unsigned count, uint8_t last_key)
{
    for (unsigned i = 0U; i < count; ++i) {
        submit_keyboard(0U, i + 1U == count ? last_key :
                            i % 2U == 0U   ? 0x04U :
                                             0U);
        if (i % 32U == 31U) {
            sleep_ms(2U);
        }
    }
}

static void test_deferred_key_overflow_leaves_no_key_down(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    assert(submit_text(0U, 0U, 20U, "11111111") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    submit_deferred_keys(JETKVM_HID_INPUT_QUEUE_LENGTH, 0x05U);
    submit_keyboard(0U, 0U);
    assert(fake_usb_report_count() < 16U);
    assert(wait_for_reports(18U, 2000U));
    sleep_ms(50U);
    assert(fake_usb_report_count() == 18U);
    EXPECT_REPORTS(16U, { 0U, 0U }, { 0U, 0U });
}

static void test_dropped_text_keeps_the_running_text(void)
{
    static char overwrite[JETKVM_HID_INPUT_TYPE_TEXT_RING_BYTES - 5U];
    char running[41];
    memset(running, '1', 40U);
    running[40] = '\0';
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    assert(submit_text(0U, 0U, 10U, running) ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(1U, 100U));
    assert(submit_text(0U, 0U, 1U, "3") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    submit_deferred_keys(JETKVM_HID_INPUT_QUEUE_LENGTH - 1U, 0U);
    assert(submit_text(0U, 0U, 1U, "4") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    sleep_ms(5U);
    memset(overwrite, '2', sizeof(overwrite) - 1U);
    (void)submit_text(0U, 0U, 1U, overwrite);
    assert(wait_for_reports(80U, 3000U));
    for (size_t i = 0U; i < 80U; ++i) {
        assert(fake_usb_report_at(i).keys[0] == (i % 2U == 0U ? 0x1eU : 0U));
    }
    assert(wait_for_reports(83U, 500U));
    sleep_ms(30U);
    assert(fake_usb_report_count() == 83U);
    EXPECT_REPORTS(80U, { 0U, 0U }, { 0U, 0x21U }, { 0U, 0U });
}

static void test_type_text_does_not_cancel_a_paste(void)
{
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST, 10U, 1U, "1") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    assert(submit_text(0U, 0U, 1U, "b") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    sleep_ms(30U);
    assert(snapshot().macro_active);
    assert(fake_usb_report_count() == 2U);
    assert(submit_text(PASTE | LAST, 10U, 1U, "c") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_REPORTS(0U, { 0U, 0x1eU }, { 0U, 0U }, { 0U, 0x06U }, { 0U, 0U },
                   { 0U, 0x05U }, { 0U, 0U });
    EXPECT_MACRO_EVENTS({ true, 10U }, { false, 10U });
}

static void test_overflow_release_waits_for_a_paste(void)
{
    jetkvm_hid_input_set_keyboard_layout(jetkvm_keyboard_layout_find("en-US"));
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST, 40U, 1U, "1") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    submit_deferred_keys(JETKVM_HID_INPUT_QUEUE_LENGTH, 0x05U);
    assert(submit_text(0U, 0U, 1U, "b") == JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    sleep_ms(30U);
    assert(fake_usb_report_count() == 2U);
    assert(submit_text(PASTE | LAST, 40U, 1U, "c") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    EXPECT_MACRO_EVENTS({ true, 40U }, { false, 40U });
    EXPECT_REPORTS(0U, { 0U, 0x1eU }, { 0U, 0U }, { 0U, 0x06U }, { 0U, 0U },
                   { 0U, 0U }, { 0U, 0x05U }, { 0U, 0U });
}

static void test_paste_ends_when_no_piece_arrives(void)
{
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST, 12U, 1U, "1") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    int64_t typed_at = esp_timer_get_time();
    sleep_ms(JETKVM_HID_INPUT_PASTE_IDLE_TIMEOUT_MS / 2U);
    assert(submit_text(PASTE, 12U, 1U, "2a") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(4U, 100U));
    sleep_ms(50U);
    assert(fake_usb_report_count() == 4U);
    assert(snapshot().macro_active);
    assert(wait_for_macro_active(false, 2U * JETKVM_HID_INPUT_PASTE_IDLE_TIMEOUT_MS));
    assert(esp_timer_get_time() - typed_at >=
           (int64_t)JETKVM_HID_INPUT_PASTE_IDLE_TIMEOUT_MS * 1500);
    EXPECT_MACRO_EVENTS({ true, 12U }, { false, 12U });
    assert(submit_text(PASTE | LAST, 12U, 1U, "3") ==
           JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED);
    assert(fake_usb_report_count() == 6U);
    assert(fake_usb_report_at(4U).keys[0] == 0x04U);
}

static void test_generation_change_ends_a_paste(void)
{
    fake_usb_reset_log();
    skip_macro_events();
    assert(submit_text(PASTE | FIRST, 11U, 1U, "1") ==
           JETKVM_HID_INPUT_SUBMIT_ACCEPTED);
    assert(wait_for_reports(2U, 100U));
    assert(jetkvm_hid_input_set_active_generation(TEXT_GENERATION + 1U) ==
           ESP_OK);
    assert(wait_for_macro_active(false, 100U));
    EXPECT_MACRO_EVENTS({ true, 11U }, { false, 11U });
}

int main(void)
{
    test_keepalive_policy_thresholds();
    test_keepalive_arrival_deadline_and_isolation();
    test_paste_before_init_is_not_ready();

    assert(jetkvm_hid_input_init() == ESP_OK);
    assert(jetkvm_hid_input_set_active_generation(1U) == ESP_OK);
    for (unsigned elapsed = 0; elapsed < 100U &&
                               fake_usb_release_all_count() == 0U;
         ++elapsed) {
        sleep_ms(1U);
    }
    assert(fake_usb_release_all_count() >= 1U);

    test_unreliable_movement_buttons();
    test_unread_mouse_report_gets_no_retry();
    uint64_t revision = snapshot().macro_state_revision;
    test_completion(&revision);
    test_cancel_during_delay(&revision);
    test_replacement_has_zero_barrier(&revision);
    test_normal_key_up_not_delayed();
    test_keyboard_revision_counts_changes();
    test_write_recovery_counts_timeouts_of_the_host_only();
    test_generation_change_cancels_and_releases();
    test_fixed_limit_rejection();
    test_detached_macro_fails_without_false_completion(&revision);
    test_usb_state_and_wake_adapter();
    test_wake_taps_shift_and_keeps_held_keys();
    test_usb_pause_preserves_latest_generation();
    test_local_mouse_without_live_generation();
    test_local_macro_without_live_generation();
    test_local_macro_does_not_interrupt_browser_macro();
    test_local_macro_replacement();
    test_local_events_without_live_generation();
    test_macro_busy_and_local_key_cancel();
    test_token_macro_reports_how_it_ended();
    test_generation_change_cancels_local_macro();
    test_generation_change_stops_local_macro_retry();
    test_cancel_stops_local_macro_retry();
    start_text_tests();
    test_type_text_uses_the_layout();
    test_type_text_keeps_held_modifiers_and_key_order();
    test_wake_taps_shift_after_typed_text();
    test_mouse_passes_typed_text();
    test_type_text_waits_for_a_macro();
    test_paste_in_one_piece();
    test_paste_pieces_of_its_run();
    test_cancel_stops_a_paste();
    test_paste_overflow_cancels_it();
    test_paste_replaces_a_macro_and_a_paste();
    test_paste_waits_for_a_busy_mailbox();
    test_cancel_stops_typed_text();
    test_paste_waits_for_earlier_typed_text();
    test_paste_ignores_held_modifiers();
    test_keys_wait_behind_a_paste();
    test_paste_waits_for_earlier_keys();
    test_paste_reuses_the_buffer_it_replaces();
    test_refused_paste_keeps_a_macro_and_typed_text();
    test_refused_macro_ends_its_run();
    test_paste_without_usb_ends_its_run();
    test_stopped_text_keeps_held_modifiers();
    test_stopped_text_keeps_a_pending_release();
    test_cancelled_macro_keeps_a_pending_release();
    test_cancel_stops_a_typed_key_retry();
    test_a_run_keeps_its_layout();
    test_type_text_composes_deprecated_marks();
    test_deferred_key_overflow_leaves_no_key_down();
    test_dropped_text_keeps_the_running_text();
    test_type_text_does_not_cancel_a_paste();
    test_overflow_release_waits_for_a_paste();
    test_paste_ends_when_no_piece_arrives();
    test_generation_change_ends_a_paste();

    assert(jetkvm_hid_input_deinit() == ESP_OK);
    puts("JetKVM HID macro bridge: OK");
    return 0;
}
