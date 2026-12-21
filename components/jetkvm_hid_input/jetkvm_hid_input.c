/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_hid_input.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "sdkconfig.h"
#endif
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif
#ifdef CONFIG_SPIRAM
#include "esp_heap_caps.h"
#endif

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#ifdef CONFIG_SPIRAM
#include "freertos/idf_additions.h"
#endif
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jetkvm_timing_log.h"

#define BRIDGE_TASK_NAME "jetkvm_hid"
#define BRIDGE_TASK_STACK_SIZE 4096U
#define BRIDGE_TASK_PRIORITY 7U
#define AUTO_RELEASE_SLOTS JETKVM_USB_HID_KEY_COUNT
#define RELEASE_IMMEDIATE_ATTEMPTS 2U
#define RELEASE_RETRY_INTERVAL_MS 100U
#define MACRO_QUEUE_LENGTH 1U
#define MACRO_EVENT_MASK (JETKVM_HID_INPUT_MACRO_EVENT_COUNT - 1U)
#define TYPE_PRESS_DELAY_MS 20U
#define TYPE_DEFAULT_RELEASE_DELAY_MS 100U
#define TYPE_STEPS_PER_CHARACTER (JETKVM_KEYBOARD_STROKES_MAX * 2U)
#define TYPE_WINDOW_BYTES 32U
#define PASTE_WINDOW_BYTES 64U
#define DEFERRED_KEYBOARD_LENGTH JETKVM_HID_INPUT_QUEUE_LENGTH
#define PASTE_POST_WAIT_MS 20U
#define USB_TRANSITION_TIMEOUT_MS 1000U
#define WAKE_KEY 0xe1U
#define WAKE_KEY_MODIFIER_BIT (1U << (WAKE_KEY - 0xe0U))
#define WAKE_RESUME_WAIT_MS 5000U
#define WAKE_RESUME_POLL_MS 10U

_Static_assert(JETKVM_USB_HID_DESCRIPTOR_STRING_CAPACITY ==
                   JETKVM_USB_DESCRIPTOR_STRING_CAPACITY,
               "USB snapshot string capacities must match");
_Static_assert(JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US >=
                   JETKVM_HID_KEEPALIVE_MAX_LATENESS_US,
               "keepalive extension must cover the jitter budget");
_Static_assert((JETKVM_HID_INPUT_MACRO_EVENT_COUNT & MACRO_EVENT_MASK) == 0U,
               "the macro event ring wraps with a mask");
_Static_assert(JETKVM_HID_INPUT_TYPE_TEXT_RING_BYTES <= UINT16_MAX &&
                   (JETKVM_HID_INPUT_TYPE_TEXT_RING_BYTES &
                    (JETKVM_HID_INPUT_TYPE_TEXT_RING_BYTES - 1U)) == 0U,
               "the typed text ring wraps with a 16-bit mask");

#ifdef CONFIG_SPIRAM
static void *paste_alloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
#define paste_free heap_caps_free
#else
#define paste_alloc malloc
#define paste_free free
#endif

void jetkvm_hid_keepalive_policy_reset(
    jetkvm_hid_keepalive_policy_state_t *state)
{
    if (state != NULL) {
        memset(state, 0, sizeof(*state));
    }
}

jetkvm_hid_keepalive_decision_t jetkvm_hid_keepalive_policy_evaluate(
    jetkvm_hid_keepalive_policy_state_t *state,
    uint32_t generation,
    uint32_t epoch,
    int64_t received_at_us,
    int64_t evaluated_at_us)
{
    jetkvm_hid_keepalive_decision_t decision = {
        .result = JETKVM_HID_KEEPALIVE_INVALID_ARGUMENT,
    };
    if (state == NULL || generation == 0U || received_at_us < 0 ||
        evaluated_at_us < received_at_us ||
        received_at_us >
            INT64_MAX - JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US) {
        return decision;
    }

    if (evaluated_at_us - received_at_us >
        JETKVM_HID_KEEPALIVE_MAX_STALENESS_US) {
        decision.result = JETKVM_HID_KEEPALIVE_REJECTED_STALE;
        return decision;
    }

    if (!state->initialized || state->generation != generation ||
        state->epoch != epoch) {
        jetkvm_hid_keepalive_policy_reset(state);
        state->generation = generation;
        state->epoch = epoch;
    } else {
        /* A keepalive can be inserted at the queue front. Never let an older
         * arrival processed later move the policy clock backwards. */
        if (received_at_us <= state->last_arrival_us) {
            decision.result = JETKVM_HID_KEEPALIVE_REJECTED_LATE;
            return decision;
        }
        if (received_at_us - state->last_timer_reset_us >
            JETKVM_HID_KEEPALIVE_MAX_STALENESS_US) {
            decision.result = JETKVM_HID_KEEPALIVE_REJECTED_STALE;
            return decision;
        }
    }

    int64_t extension_us = JETKVM_HID_KEEPALIVE_BASE_EXTENSION_US;
    if (state->initialized) {
        const int64_t interval_us =
            received_at_us - state->last_arrival_us;
        const int64_t lateness_us =
            interval_us - JETKVM_HID_KEEPALIVE_EXPECTED_INTERVAL_US;
        if (lateness_us > JETKVM_HID_KEEPALIVE_MAX_LATENESS_US) {
            decision.result = JETKVM_HID_KEEPALIVE_REJECTED_LATE;
            return decision;
        }
        if (lateness_us > 0) {
            extension_us -= lateness_us;
            decision.result = JETKVM_HID_KEEPALIVE_JITTER_ADJUSTED;
        } else {
            decision.result = JETKVM_HID_KEEPALIVE_ACCEPTED;
        }
    } else {
        decision.result = JETKVM_HID_KEEPALIVE_ACCEPTED;
    }

    decision.extension_us = extension_us;
    decision.deadline_us = received_at_us + extension_us;
    state->initialized = true;
    state->generation = generation;
    state->epoch = epoch;
    state->last_arrival_us = received_at_us;
    state->last_timer_reset_us = received_at_us;
    return decision;
}

typedef enum {
    COMMAND_KEYBOARD,
    COMMAND_KEYPRESS,
    COMMAND_ABSOLUTE_MOUSE,
    COMMAND_RELATIVE_MOUSE,
    COMMAND_WHEEL,
    COMMAND_MOUSE_MOVE,
    COMMAND_TYPE_TEXT,
    COMMAND_KEEPALIVE,
    COMMAND_WAKE_KEY,
    COMMAND_RELEASE_ALL,
    COMMAND_PAUSE,
    COMMAND_RESUME,
    COMMAND_SHUTDOWN,
} command_type_t;

typedef struct {
    command_type_t type;
    bool local;
    uint32_t generation;
    uint32_t epoch;
    uint32_t barrier_token;
    /* Non-zero for a macro step: a later cancel stops its retries. */
    uint32_t macro_action_sequence;
    uint32_t type_action_sequence;
    uint32_t order;
    int64_t received_at_us;
    union {
        jetkvm_hidrpc_keyboard_report_t keyboard;
        jetkvm_hidrpc_keypress_report_t keypress;
        jetkvm_hidrpc_abs_mouse_report_t absolute_mouse;
        jetkvm_hidrpc_rel_mouse_report_t relative_mouse;
        jetkvm_hidrpc_wheel_report_t wheel;
        struct {
            int8_t dx;
            int8_t dy;
        } mouse_move;
        struct {
            uint32_t offset;
            uint32_t sequence;
            uint16_t size;
            uint16_t delay_ms;
        } type_text;
    } data;
} input_command_t;

typedef struct {
    uint32_t generation;
    uint32_t epoch;
    uint32_t action_sequence;
    /* A device-owned macro (MQTT, runKeyboardMacro) has no generation. It
     * lives in its epoch, so every release barrier still cancels it. */
    bool local;
    bool paste;
    bool after_text;
    uint8_t run;
    uint16_t delay_ms;
    uint32_t text_epoch;
    uint32_t text_head;
    uint32_t step_count;
    jetkvm_hidrpc_macro_step_t steps[JETKVM_HIDRPC_MACRO_MAX_STEPS];
} macro_command_t;

typedef struct {
    bool active;
    uint32_t next_step;
    int64_t next_step_at_us;
    macro_command_t command;
    bool paste_waiting;
    bool paste_after_cr;
    uint32_t paste_read;
    uint32_t paste_seen;
    int64_t paste_idle_deadline_us;
    const jetkvm_keyboard_layout_t *layout;
} macro_runtime_t;

typedef struct {
    bool active;
    bool started;
    bool after_cr;
    uint8_t held;
    uint8_t step_count;
    uint8_t next_step;
    uint32_t read;
    int64_t next_step_at_us;
    input_command_t command;
    const jetkvm_keyboard_layout_t *layout;
    jetkvm_hidrpc_macro_step_t steps[TYPE_STEPS_PER_CHARACTER];
} type_runtime_t;

typedef struct {
    uint8_t *buffer;
    uint32_t sequence;
    uint32_t size;
    uint8_t run;
    bool last;
    bool writing;
    bool release;
} paste_state_t;

typedef struct {
    uint8_t usage;
    uint32_t generation;
    uint32_t epoch;
    int64_t deadline_us;
} automatic_release_t;

typedef struct {
    bool initialized;
    bool initializing;
    bool stopping;
    bool usb_available;
    bool worker_paused;
    bool accepting_input;
    uint32_t active_generation;
    uint32_t active_epoch;
    uint8_t keyboard_leds;
    uint8_t submitted_absolute_buttons;
    uint8_t submitted_relative_buttons;
    bool local_mouse_held;
    bool local_keys_held;
    bool overflow_release;
    uint32_t macro_action_sequence;
    uint32_t macro_cancel_sequence;
    uint32_t type_cancel_sequence;
    bool macro_active;
    /* Set while the worker holds a macro it took from the mailbox and has
     * not yet started, so a submit that must not replace a macro sees it. */
    bool macro_starting;
    uint8_t macro_run;
    uint8_t mailbox_run;
    uint32_t mailbox_paste;
    uint32_t mailbox_sequence;
    /* The last macro of an API token: its action sequence, its state and
     * the request to stop it alone. */
    uint32_t token_run;
    jetkvm_hid_input_token_macro_state_t token_state;
    bool token_stop;
    jetkvm_hid_input_macro_event_t macro_events[JETKVM_HID_INPUT_MACRO_EVENT_COUNT];
    uint32_t macro_event_sequence;
    paste_state_t paste;
    uint32_t type_ring_epoch;
    uint32_t type_ring_head;
    uint32_t type_ring_tail;
    uint32_t type_ring_retired;
    const jetkvm_keyboard_layout_t *layout;
    uint32_t macro_step_index;
    uint32_t macro_step_count;
    uint64_t macro_state_revision;
    uint32_t keyboard_revision;
    int64_t last_user_input_us;
    TaskHandle_t worker_task;
    QueueHandle_t queue;
    QueueHandle_t macro_queue;
    SemaphoreHandle_t worker_done;
    SemaphoreHandle_t pause_done;
    SemaphoreHandle_t resume_done;
    esp_err_t pause_result;
    esp_err_t resume_result;
    uint32_t barrier_sequence;
    uint32_t pause_ack_token;
    uint32_t resume_ack_token;
    SemaphoreHandle_t admin_mutex;
    SemaphoreHandle_t macro_mutex;
    jetkvm_hid_input_stats_t stats;
} bridge_context_t;

static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static bridge_context_t s_ctx;
static StaticQueue_t s_queue_control;
static EXT_RAM_BSS_ATTR uint8_t s_queue_storage[JETKVM_HID_INPUT_QUEUE_LENGTH *
                                                sizeof(input_command_t)];
static StaticQueue_t s_macro_queue_control;
static EXT_RAM_BSS_ATTR uint8_t s_macro_queue_storage[MACRO_QUEUE_LENGTH *
                                                      sizeof(macro_command_t)];
static EXT_RAM_BSS_ATTR macro_command_t s_incoming_macro;
static EXT_RAM_BSS_ATTR macro_command_t s_discarded_macro;
static EXT_RAM_BSS_ATTR macro_command_t s_paste_macro;
static EXT_RAM_BSS_ATTR uint8_t
    s_type_ring[JETKVM_HID_INPUT_TYPE_TEXT_RING_BYTES];
static StaticSemaphore_t s_worker_done_storage;
static StaticSemaphore_t s_pause_done_storage;
static StaticSemaphore_t s_resume_done_storage;
static StaticSemaphore_t s_admin_mutex_storage;
static StaticSemaphore_t s_macro_mutex_storage;

static TickType_t milliseconds_to_ticks_ceil(uint32_t milliseconds)
{
    TickType_t ticks = pdMS_TO_TICKS(milliseconds);
    if (ticks == 0U) {
        ticks = 1U;
    }
    return ticks;
}

static TickType_t deadline_remaining_ticks(int64_t deadline_us)
{
    int64_t remaining_us = deadline_us - esp_timer_get_time();
    if (remaining_us <= 0) {
        return 0;
    }
    uint64_t remaining_ms = ((uint64_t)remaining_us + 999U) / 1000U;
    return milliseconds_to_ticks_ceil(
        remaining_ms > UINT32_MAX ? UINT32_MAX : (uint32_t)remaining_ms);
}

static uint32_t next_macro_action_sequence_locked(void)
{
    s_ctx.macro_action_sequence++;
    if (s_ctx.macro_action_sequence == 0U) {
        s_ctx.macro_action_sequence++;
    }
    return s_ctx.macro_action_sequence;
}

static void notify_worker(void)
{
    TaskHandle_t worker;
    portENTER_CRITICAL(&s_state_lock);
    worker = s_ctx.worker_task;
    portEXIT_CRITICAL(&s_state_lock);
    if (worker != NULL) {
        xTaskNotifyGive(worker);
    }
}

static void push_macro_event_locked(bool active, uint8_t run)
{
    s_ctx.macro_events[s_ctx.macro_event_sequence & MACRO_EVENT_MASK] =
        (jetkvm_hid_input_macro_event_t){
            .active = active,
            .run = run,
        };
    s_ctx.macro_event_sequence++;
}

/* The writer copies outside the lock, so a paste it writes to is freed when
 * the writer finishes. Returns the buffer to free after the lock. */
static uint8_t *release_paste_locked(uint32_t sequence)
{
    if (s_ctx.paste.buffer == NULL || s_ctx.paste.sequence != sequence) {
        return NULL;
    }
    if (s_ctx.paste.writing) {
        s_ctx.paste.release = true;
        return NULL;
    }
    uint8_t *buffer = s_ctx.paste.buffer;
    memset(&s_ctx.paste, 0, sizeof(s_ctx.paste));
    return buffer;
}

static void end_token_macro_locked(uint32_t action_sequence, bool completed)
{
    if (s_ctx.token_run == action_sequence &&
        s_ctx.token_state == JETKVM_HID_INPUT_TOKEN_MACRO_RUNNING) {
        s_ctx.token_state = completed ?
            JETKVM_HID_INPUT_TOKEN_MACRO_COMPLETED :
            JETKVM_HID_INPUT_TOKEN_MACRO_STOPPED;
    }
}

static void end_macro_run(const macro_command_t *macro)
{
    portENTER_CRITICAL(&s_state_lock);
    push_macro_event_locked(false, macro->run);
    uint8_t *released =
        macro->paste ? release_paste_locked(macro->action_sequence) : NULL;
    portEXIT_CRITICAL(&s_state_lock);
    paste_free(released);
}

static void publish_macro_state_locked(const macro_runtime_t *runtime)
{
    if (runtime != NULL && runtime->active) {
        s_ctx.macro_active = true;
        s_ctx.macro_run = runtime->command.run;
        s_ctx.macro_step_index = runtime->next_step;
        s_ctx.macro_step_count = runtime->command.step_count;
    } else {
        s_ctx.macro_active = false;
        s_ctx.macro_run = 0U;
        s_ctx.macro_step_index = 0U;
        s_ctx.macro_step_count = 0U;
    }
    s_ctx.macro_state_revision++;
}

static void publish_macro_state(const macro_runtime_t *runtime)
{
    portENTER_CRITICAL(&s_state_lock);
    publish_macro_state_locked(runtime);
    portEXIT_CRITICAL(&s_state_lock);
}

static uint32_t macro_cancel_sequence(void)
{
    uint32_t sequence;
    portENTER_CRITICAL(&s_state_lock);
    sequence = s_ctx.macro_cancel_sequence;
    portEXIT_CRITICAL(&s_state_lock);
    return sequence;
}

static bool token_stop_requested(uint32_t action_sequence)
{
    portENTER_CRITICAL(&s_state_lock);
    bool stop = s_ctx.token_stop && s_ctx.token_run == action_sequence;
    portEXIT_CRITICAL(&s_state_lock);
    return stop;
}

static void record_usb_result(esp_err_t error)
{
    if (error == ESP_OK) {
        return;
    }
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.usb_errors++;
    portEXIT_CRITICAL(&s_state_lock);
}

/* Keyboard write-timeout streak, mirroring upstream usbgadget/recovery.go:
 * HidWriteTimeoutEscalationThreshold = 3, HidWriteRecoveryRetryInterval = 30 s.
 * Only the HID worker touches these. */
#define HID_WRITE_TIMEOUT_ESCALATION_THRESHOLD 3U
#define HID_WRITE_RECOVERY_RETRY_INTERVAL_US (INT64_C(30) * 1000000)
/* Upstream usbgadget hidWriteTimeout. */
#define HID_WRITE_DEADLINE_US (INT64_C(100) * 1000)
static jetkvm_hid_write_recovery_fn s_write_recovery_fn;
static void *s_write_recovery_ctx;
static jetkvm_hid_keyboard_changed_fn s_keyboard_changed_fn;
static void *s_keyboard_changed_ctx;
static unsigned s_keyboard_timeout_streak;
static int64_t s_last_write_recovery_us;

esp_err_t jetkvm_hid_input_set_write_recovery_handler(
    jetkvm_hid_write_recovery_fn handler, void *ctx)
{
    s_write_recovery_fn = handler;
    s_write_recovery_ctx = ctx;
    return ESP_OK;
}

esp_err_t jetkvm_hid_input_set_keyboard_changed_handler(
    jetkvm_hid_keyboard_changed_fn handler, void *ctx)
{
    s_keyboard_changed_fn = handler;
    s_keyboard_changed_ctx = ctx;
    return ESP_OK;
}

/* The keyboard state at the last revision; only the HID worker uses it. */
static jetkvm_usb_hid_keyboard_state_t s_revision_keyboard;

/* Tell the consumer the host accepted a keyboard change; runs on the HID worker.
 * The revision lets a consumer that reads the state later see a change that
 * was undone before it read, such as a short press and its release. A report
 * that leaves the keys as they were, such as an auto-repeated key down, does
 * not advance it. */
static void note_keyboard_changed(void)
{
    jetkvm_usb_hid_keyboard_state_t keyboard;
    if (jetkvm_usb_hid_get_keyboard_state(&keyboard) == ESP_OK &&
        memcmp(&keyboard, &s_revision_keyboard, sizeof(keyboard)) != 0) {
        s_revision_keyboard = keyboard;
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.keyboard_revision++;
        portEXIT_CRITICAL(&s_state_lock);
    }
    if (s_keyboard_changed_fn) {
        s_keyboard_changed_fn(s_keyboard_changed_ctx);
    }
}

static void note_keyboard_write_result(int type, esp_err_t error)
{
    if (type != COMMAND_KEYBOARD && type != COMMAND_KEYPRESS) {
        return;
    }
    if (error != ESP_ERR_TIMEOUT && error != ESP_ERR_NOT_FINISHED) {
        s_keyboard_timeout_streak = 0;
        return;
    }
    jetkvm_usb_hid_state_t usb = {0};
    if (jetkvm_usb_hid_get_state(&usb) != ESP_OK || !usb.initialized ||
        !usb.mounted || usb.suspended) {
        /* Not configured: the host is gone or asleep, nothing to recover. */
        s_keyboard_timeout_streak = 0;
        return;
    }
    if (jetkvm_usb_hid_bus_events_waiting()) {
        /* The report may have waited for this device and not for the host:
         * TinyUSB's task, which is below this worker and shares its core
         * with other work, has not handled what the bus sent, and the
         * completion of the report before this one can be among it. Such a
         * timeout is no sign of a host that stopped reading, so it does not
         * count. It does not end the streak either: only a report that the
         * host took does. */
        return;
    }
    if (++s_keyboard_timeout_streak < HID_WRITE_TIMEOUT_ESCALATION_THRESHOLD) {
        return;
    }
    const int64_t now_us = esp_timer_get_time();
    if (s_last_write_recovery_us != 0 &&
        now_us - s_last_write_recovery_us < HID_WRITE_RECOVERY_RETRY_INTERVAL_US) {
        return;
    }
    s_last_write_recovery_us = now_us;
    const unsigned streak = s_keyboard_timeout_streak;
    s_keyboard_timeout_streak = 0;
    if (s_write_recovery_fn) {
        s_write_recovery_fn(streak, s_write_recovery_ctx);
    }
}

static void record_user_input_now(void)
{
    int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.last_user_input_us = now_us;
    portEXIT_CRITICAL(&s_state_lock);
}

static bool generation_is_active(uint32_t generation, uint32_t epoch)
{
    bool active;
    portENTER_CRITICAL(&s_state_lock);
    active = s_ctx.initialized && !s_ctx.stopping &&
             s_ctx.accepting_input && generation != 0U &&
             generation == s_ctx.active_generation &&
             epoch == s_ctx.active_epoch;
    portEXIT_CRITICAL(&s_state_lock);
    return active;
}

static bool local_epoch_is_active(uint32_t epoch)
{
    bool active;
    portENTER_CRITICAL(&s_state_lock);
    active = s_ctx.initialized && !s_ctx.stopping && s_ctx.usb_available &&
             !s_ctx.worker_paused && epoch == s_ctx.active_epoch;
    portEXIT_CRITICAL(&s_state_lock);
    return active;
}

static bool macro_is_live(const macro_command_t *macro)
{
    return macro->local ? local_epoch_is_active(macro->epoch) :
                          generation_is_active(macro->generation,
                                               macro->epoch);
}

static bool is_modifier_usage(uint8_t usage)
{
    return usage >= 0xe0U && usage <= 0xe7U;
}

static void clear_automatic_releases(
    automatic_release_t releases[],
    jetkvm_hid_keepalive_policy_state_t *keepalive)
{
    memset(releases, 0,
           sizeof(automatic_release_t) * AUTO_RELEASE_SLOTS);
    jetkvm_hid_keepalive_policy_reset(keepalive);
}

static void remove_automatic_release(automatic_release_t releases[],
                                     uint8_t usage)
{
    for (size_t i = 0; i < AUTO_RELEASE_SLOTS; ++i) {
        if (releases[i].usage == usage) {
            memset(&releases[i], 0, sizeof(releases[i]));
        }
    }
}

static void arm_automatic_release(automatic_release_t releases[],
                                  uint8_t usage, uint32_t generation,
                                  uint32_t epoch, int64_t now_us)
{
    size_t free_index = AUTO_RELEASE_SLOTS;
    for (size_t i = 0; i < AUTO_RELEASE_SLOTS; ++i) {
        if (releases[i].usage == usage) {
            free_index = i;
            break;
        }
        if (releases[i].usage == 0U && free_index == AUTO_RELEASE_SLOTS) {
            free_index = i;
        }
    }
    if (free_index == AUTO_RELEASE_SLOTS) {
        return;
    }
    releases[free_index] = (automatic_release_t) {
        .usage = usage,
        .generation = generation,
        .epoch = epoch,
        .deadline_us = now_us +
                       (int64_t)JETKVM_HID_INPUT_KEYPRESS_RELEASE_MS * 1000,
    };
}

static void extend_automatic_releases(automatic_release_t releases[],
                                      uint32_t generation, uint32_t epoch,
                                      int64_t deadline_us)
{
    for (size_t i = 0; i < AUTO_RELEASE_SLOTS; ++i) {
        if (releases[i].usage != 0U &&
            releases[i].generation == generation &&
            releases[i].epoch == epoch) {
            releases[i].deadline_us = deadline_us;
        }
    }
}

static TickType_t next_automatic_release_wait(
    const automatic_release_t releases[], int64_t now_us)
{
    int64_t nearest = INT64_MAX;
    for (size_t i = 0; i < AUTO_RELEASE_SLOTS; ++i) {
        if (releases[i].usage != 0U && releases[i].deadline_us < nearest) {
            nearest = releases[i].deadline_us;
        }
    }
    if (nearest == INT64_MAX) {
        return portMAX_DELAY;
    }
    if (nearest <= now_us) {
        return 0;
    }

    const uint64_t remaining_ms =
        (uint64_t)(nearest - now_us + 999) / 1000U;
    TickType_t wait = pdMS_TO_TICKS(remaining_ms);
    return wait == 0 ? 1 : wait;
}

static bool execute_release_all(
    automatic_release_t releases[],
    jetkvm_hid_keepalive_policy_state_t *keepalive)
{
    clear_automatic_releases(releases, keepalive);
    esp_err_t error = ESP_FAIL;
    bool complete = false;
    jetkvm_usb_hid_state_t usb = {0};
    for (uint32_t attempt = 0; attempt < RELEASE_IMMEDIATE_ATTEMPTS;
         ++attempt) {
        error = jetkvm_usb_hid_release_all();
        if (error == ESP_OK) {
            note_keyboard_write_result(COMMAND_KEYBOARD, ESP_OK);
            note_keyboard_changed();
            complete = true;
            break;
        }
        bool have_usb = jetkvm_usb_hid_get_state(&usb) == ESP_OK;
        if (have_usb && (!usb.initialized || !usb.mounted)) {
            /* A detached host cannot retain input, and TinyUSB has already
             * cleared the low-level shadow in its detach callback. */
            complete = true;
            break;
        }
        if (!have_usb || usb.suspended ||
            attempt + 1U >= RELEASE_IMMEDIATE_ATTEMPTS) {
            break;
        }
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.release_retries++;
        portEXIT_CRITICAL(&s_state_lock);
        /* Explicitly yield one tick to the TinyUSB task. */
        vTaskDelay(1);
    }
    if (!complete) {
        record_usb_result(error);
        /* A wedged host HID driver shows up here first: the release barrier
         * blocks every later key command, so the keyboard write streak must
         * count these failures too (upstream times out the same report). */
        note_keyboard_write_result(COMMAND_KEYBOARD, error);
    }
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.release_pending = !complete;
    if (complete) {
        s_ctx.stats.releases_completed++;
    } else {
        s_ctx.stats.release_failures++;
    }
    portEXIT_CRITICAL(&s_state_lock);
    return !complete;
}

static bool process_expired_releases(
    automatic_release_t releases[],
    jetkvm_hid_keepalive_policy_state_t *keepalive,
    int64_t now_us)
{
    for (size_t i = 0; i < AUTO_RELEASE_SLOTS; ++i) {
        automatic_release_t release = releases[i];
        if (release.usage == 0U || release.deadline_us > now_us) {
            continue;
        }
        memset(&releases[i], 0, sizeof(releases[i]));
        if (release.generation == 0U ?
                !local_epoch_is_active(release.epoch) :
                !generation_is_active(release.generation, release.epoch)) {
            continue;
        }

        esp_err_t error = jetkvm_usb_hid_keypress(release.usage, false);
        record_usb_result(error);
        note_keyboard_write_result(COMMAND_KEYPRESS, error);
        jetkvm_hid_keepalive_policy_reset(keepalive);
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.automatic_key_releases++;
        portEXIT_CRITICAL(&s_state_lock);
        if (error == ESP_OK) {
            note_keyboard_changed();
        }
        if (error != ESP_OK) {
            return execute_release_all(releases, keepalive);
        }
    }
    return false;
}

static void count_processed(command_type_t type)
{
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.processed++;
    switch (type) {
    case COMMAND_KEYBOARD:
        s_ctx.stats.keyboard_reports++;
        break;
    case COMMAND_KEYPRESS:
        s_ctx.stats.keypress_reports++;
        break;
    case COMMAND_ABSOLUTE_MOUSE:
        s_ctx.stats.absolute_mouse_reports++;
        break;
    case COMMAND_RELATIVE_MOUSE:
        s_ctx.stats.relative_mouse_reports++;
        break;
    case COMMAND_WHEEL:
        s_ctx.stats.wheel_reports++;
        break;
    case COMMAND_MOUSE_MOVE:
        s_ctx.stats.local_mouse_moves++;
        break;
    case COMMAND_KEEPALIVE:
        s_ctx.stats.keepalives++;
        break;
    case COMMAND_TYPE_TEXT:
    case COMMAND_WAKE_KEY:
    case COMMAND_RELEASE_ALL:
    case COMMAND_PAUSE:
    case COMMAND_RESUME:
    case COMMAND_SHUTDOWN:
        break;
    }
    portEXIT_CRITICAL(&s_state_lock);
}

static void record_keepalive_decision(
    jetkvm_hid_keepalive_result_t result)
{
    portENTER_CRITICAL(&s_state_lock);
    switch (result) {
    case JETKVM_HID_KEEPALIVE_JITTER_ADJUSTED:
        s_ctx.stats.keepalives_jitter_adjusted++;
        break;
    case JETKVM_HID_KEEPALIVE_REJECTED_LATE:
        s_ctx.stats.keepalives_rejected_late++;
        break;
    case JETKVM_HID_KEEPALIVE_REJECTED_STALE:
        s_ctx.stats.keepalives_rejected_stale++;
        break;
    case JETKVM_HID_KEEPALIVE_ACCEPTED:
        break;
    case JETKVM_HID_KEEPALIVE_INVALID_ARGUMENT:
        s_ctx.stats.invalid_events++;
        break;
    }
    portEXIT_CRITICAL(&s_state_lock);
}

static esp_err_t submit_usb_command(const input_command_t *command)
{
    switch (command->type) {
    case COMMAND_KEYBOARD:
        return jetkvm_usb_hid_keyboard_report(
            command->data.keyboard.modifier, command->data.keyboard.keys);
    case COMMAND_KEYPRESS:
        return jetkvm_usb_hid_keypress(command->data.keypress.key,
                                       command->data.keypress.pressed);
    case COMMAND_ABSOLUTE_MOUSE:
        return jetkvm_usb_hid_absolute_mouse_report(
            command->data.absolute_mouse.x,
            command->data.absolute_mouse.y,
            command->data.absolute_mouse.buttons);
    case COMMAND_RELATIVE_MOUSE:
        return jetkvm_usb_hid_relative_mouse_report(
            command->data.relative_mouse.dx,
            command->data.relative_mouse.dy,
            command->data.relative_mouse.buttons, 0, 0);
    case COMMAND_WHEEL:
        return jetkvm_usb_hid_wheel_report(
            command->data.wheel.wheel_y, command->data.wheel.wheel_x);
    case COMMAND_MOUSE_MOVE:
        return jetkvm_usb_hid_mouse_move(command->data.mouse_move.dx,
                                         command->data.mouse_move.dy);
    case COMMAND_TYPE_TEXT:
    case COMMAND_KEEPALIVE:
    case COMMAND_WAKE_KEY:
    case COMMAND_RELEASE_ALL:
    case COMMAND_PAUSE:
    case COMMAND_RESUME:
    case COMMAND_SHUTDOWN:
        return ESP_OK;
    }
    return ESP_ERR_INVALID_ARG;
}

typedef enum {
    /* Cleanup reports and device-owned mouse reports. */
    RETRY_ALWAYS,
    RETRY_WHILE_GENERATION_ACTIVE,
    /* Steps of a device-owned macro: they have no generation. */
    RETRY_WHILE_LOCAL_EPOCH_ACTIVE,
} retry_liveness_t;

static bool retry_is_live(const input_command_t *command,
                          retry_liveness_t liveness)
{
    if (liveness != RETRY_ALWAYS && command->macro_action_sequence != 0U &&
        (macro_cancel_sequence() > command->macro_action_sequence ||
         token_stop_requested(command->macro_action_sequence))) {
        return false;
    }
    if (liveness != RETRY_ALWAYS && command->type_action_sequence != 0U) {
        portENTER_CRITICAL(&s_state_lock);
        bool cancelled =
            s_ctx.type_cancel_sequence > command->type_action_sequence;
        portEXIT_CRITICAL(&s_state_lock);
        if (cancelled) {
            return false;
        }
    }
    switch (liveness) {
    case RETRY_WHILE_GENERATION_ACTIVE:
        return generation_is_active(command->generation, command->epoch);
    case RETRY_WHILE_LOCAL_EPOCH_ACTIVE:
        return local_epoch_is_active(command->epoch);
    case RETRY_ALWAYS:
        break;
    }
    return true;
}

static esp_err_t submit_usb_command_with_retry(
    const input_command_t *command, retry_liveness_t liveness)
{
    esp_err_t error = submit_usb_command(command);
    bool retryable_type = command->type != COMMAND_WHEEL;
    bool may_retry = retry_is_live(command, liveness);
    /* Upstream writes keyboard reports with a 100 ms deadline (hidWriteTimeout)
     * so a burst that outruns the host's interrupt polling is queued, not
     * dropped, and only a host that stops polling for the whole deadline
     * counts as a write timeout.  Other reports keep the single quick retry. */
    const bool keyboard = command->type == COMMAND_KEYBOARD ||
                          command->type == COMMAND_KEYPRESS;
    const int64_t deadline_us = esp_timer_get_time() + HID_WRITE_DEADLINE_US;
    /* ESP_ERR_NOT_FINISHED on a mouse report means the host does not read
     * the mouse. A retry cannot succeed, and its delay holds up the key
     * reports that wait in the queue. */
    while (retryable_type &&
           (error == ESP_ERR_TIMEOUT ||
            (keyboard && error == ESP_ERR_NOT_FINISHED)) &&
           may_retry) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.usb_report_retries++;
        portEXIT_CRITICAL(&s_state_lock);
        vTaskDelay(1);
        if (!retry_is_live(command, liveness)) {
            break;
        }
        error = submit_usb_command(command);
        if (!keyboard || esp_timer_get_time() >= deadline_us) {
            break;
        }
    }
    return error;
}

static void finish_macro(macro_runtime_t *runtime, bool completed,
                         bool failed, bool replaced)
{
    if (!runtime->active) {
        return;
    }
    portENTER_CRITICAL(&s_state_lock);
    if (failed) {
        s_ctx.stats.macro_failed++;
    } else if (completed) {
        s_ctx.stats.macro_completed++;
    } else {
        s_ctx.stats.macro_cancelled++;
    }
    if (replaced) {
        s_ctx.stats.macro_replaced++;
    }
    end_token_macro_locked(runtime->command.action_sequence,
                           completed && !failed);
    portEXIT_CRITICAL(&s_state_lock);
    runtime->active = false;
    publish_macro_state(NULL);
    end_macro_run(&runtime->command);
}

static bool cancel_active_macro(macro_runtime_t *runtime, bool replaced,
                                automatic_release_t releases[],
                                jetkvm_hid_keepalive_policy_state_t *keepalive)
{
    if (!runtime->active) {
        return false;
    }

    input_command_t clear = {
        .type = COMMAND_KEYBOARD,
        .generation = runtime->command.generation,
        .epoch = runtime->command.epoch,
    };
    esp_err_t error = submit_usb_command_with_retry(&clear, RETRY_ALWAYS);
    note_keyboard_write_result(COMMAND_KEYBOARD, error);
    if (error == ESP_OK) {
        note_keyboard_changed();
        clear_automatic_releases(releases, keepalive);
    }
    record_usb_result(error);
    count_processed(COMMAND_KEYBOARD);
    finish_macro(runtime, false, false, replaced);
    return error == ESP_OK ? false :
                             execute_release_all(releases, keepalive);
}

static int64_t macro_due_at(const macro_runtime_t *runtime)
{
    return runtime->paste_waiting ? runtime->paste_idle_deadline_us :
                                    runtime->next_step_at_us;
}

static bool macro_is_due(const macro_runtime_t *runtime, int64_t now_us)
{
    return runtime->active && macro_due_at(runtime) <= now_us;
}

static TickType_t next_macro_wait(const macro_runtime_t *runtime,
                                  int64_t now_us)
{
    if (!runtime->active) {
        return portMAX_DELAY;
    }
    if (macro_due_at(runtime) <= now_us) {
        return 0;
    }
    uint64_t remaining_ms =
        (uint64_t)(macro_due_at(runtime) - now_us + 999) / 1000U;
    TickType_t wait = pdMS_TO_TICKS(remaining_ms);
    return wait == 0 ? 1 : wait;
}

static uint16_t release_delay_ms(uint16_t delay_ms)
{
    return delay_ms == 0U ? TYPE_DEFAULT_RELEASE_DELAY_MS : delay_ms;
}

static const jetkvm_keyboard_layout_t *typing_layout(void)
{
    portENTER_CRITICAL(&s_state_lock);
    const jetkvm_keyboard_layout_t *layout = s_ctx.layout;
    portEXIT_CRITICAL(&s_state_lock);
    return layout;
}

static uint32_t character_steps(const jetkvm_keyboard_layout_t *layout,
                                uint32_t character, uint8_t held,
                                uint16_t delay_ms,
                                jetkvm_hidrpc_macro_step_t *steps)
{
    jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX];
    size_t count = jetkvm_keyboard_layout_strokes(layout, character, strokes);
    for (size_t i = 0U; i < count; ++i) {
        steps[2U * i] = (jetkvm_hidrpc_macro_step_t){
            .modifier = (uint8_t)(held | strokes[i].modifier),
            .keys = { strokes[i].key },
            .delay_ms = TYPE_PRESS_DELAY_MS,
        };
        steps[2U * i + 1U] = (jetkvm_hidrpc_macro_step_t){
            .modifier = held,
            .delay_ms = release_delay_ms(delay_ms),
        };
    }
    return (uint32_t)(2U * count);
}

static size_t paste_window(macro_runtime_t *runtime, uint8_t *window,
                           bool *complete, bool *closed)
{
    size_t size = 0U;
    portENTER_CRITICAL(&s_state_lock);
    const paste_state_t *paste = &s_ctx.paste;
    *closed = paste->buffer == NULL ||
              paste->sequence != runtime->command.action_sequence;
    if (!*closed) {
        size = paste->size - runtime->paste_read;
        if (size > PASTE_WINDOW_BYTES) {
            size = PASTE_WINDOW_BYTES;
        }
        memcpy(window, paste->buffer + runtime->paste_read, size);
        *complete = paste->last &&
                    runtime->paste_read + size == paste->size;
    }
    portEXIT_CRITICAL(&s_state_lock);
    return size;
}

static bool paste_has_news(const macro_runtime_t *runtime)
{
    portENTER_CRITICAL(&s_state_lock);
    const paste_state_t *paste = &s_ctx.paste;
    bool news = paste->buffer == NULL ||
                paste->sequence != runtime->command.action_sequence ||
                paste->last || paste->size > runtime->paste_seen;
    portEXIT_CRITICAL(&s_state_lock);
    return news;
}

static bool refill_paste(macro_runtime_t *runtime)
{
    const jetkvm_keyboard_layout_t *layout = runtime->layout;
    macro_command_t *command = &runtime->command;
    command->step_count = 0U;
    runtime->next_step = 0U;
    for (;;) {
        uint8_t window[PASTE_WINDOW_BYTES];
        bool complete = false;
        bool closed = false;
        size_t size = paste_window(runtime, window, &complete, &closed);
        if (closed) {
            return false;
        }
        size_t used = 0U;
        while (command->step_count + TYPE_STEPS_PER_CHARACTER <=
               JETKVM_HIDRPC_MACRO_MAX_STEPS) {
            uint32_t character = 0U;
            size_t length = jetkvm_keyboard_text_next(
                window + used, size - used, complete,
                &runtime->paste_after_cr, &character);
            if (length == 0U && used == 0U && size == sizeof(window)) {
                length = jetkvm_keyboard_text_next(
                    window, size, true, &runtime->paste_after_cr,
                    &character);
            }
            if (length == 0U) {
                break;
            }
            used += length;
            if (character != 0U) {
                command->step_count += character_steps(
                    layout, character, 0U, command->delay_ms,
                    &command->steps[command->step_count]);
            }
        }
        runtime->paste_read += (uint32_t)used;
        if (command->step_count != 0U) {
            return true;
        }
        if (used == 0U) {
            if (complete) {
                return false;
            }
            runtime->paste_seen = runtime->paste_read + (uint32_t)size;
            runtime->paste_waiting = true;
            runtime->paste_idle_deadline_us = esp_timer_get_time() +
                (int64_t)JETKVM_HID_INPUT_PASTE_IDLE_TIMEOUT_MS * 1000;
            return true;
        }
    }
}

static bool close_idle_paste(macro_runtime_t *runtime)
{
    portENTER_CRITICAL(&s_state_lock);
    bool writing = s_ctx.paste.sequence == runtime->command.action_sequence &&
                   s_ctx.paste.writing;
    if (!writing &&
        s_ctx.paste.sequence == runtime->command.action_sequence &&
        s_ctx.paste.size <= runtime->paste_seen) {
        s_ctx.paste.last = true;
    }
    portEXIT_CRITICAL(&s_state_lock);
    if (writing) {
        runtime->paste_idle_deadline_us = esp_timer_get_time() +
            (int64_t)JETKVM_HID_INPUT_PASTE_IDLE_TIMEOUT_MS * 1000;
        return false;
    }
    runtime->paste_waiting = false;
    return true;
}

static bool process_macro_due(macro_runtime_t *runtime,
                              automatic_release_t releases[],
                              jetkvm_hid_keepalive_policy_state_t *keepalive,
                              int64_t now_us)
{
    if (!macro_is_due(runtime, now_us)) {
        return false;
    }
    if (!macro_is_live(&runtime->command) ||
        macro_cancel_sequence() > runtime->command.action_sequence ||
        token_stop_requested(runtime->command.action_sequence)) {
        return cancel_active_macro(runtime, false, releases, keepalive);
    }
    if (runtime->paste_waiting && !close_idle_paste(runtime)) {
        return false;
    }
    if (runtime->next_step >= runtime->command.step_count &&
        (!runtime->command.paste || !refill_paste(runtime))) {
        finish_macro(runtime, true, false, false);
        return false;
    }
    if (runtime->paste_waiting) {
        return false;
    }

    const jetkvm_hidrpc_macro_step_t *step =
        &runtime->command.steps[runtime->next_step];
    input_command_t command = {
        .type = COMMAND_KEYBOARD,
        .local = runtime->command.local,
        .generation = runtime->command.generation,
        .epoch = runtime->command.epoch,
        .macro_action_sequence = runtime->command.action_sequence,
        .data.keyboard.modifier = step->modifier,
    };
    memcpy(command.data.keyboard.keys, step->keys,
           sizeof(command.data.keyboard.keys));
    esp_err_t error = submit_usb_command_with_retry(
        &command, runtime->command.local ? RETRY_WHILE_LOCAL_EPOCH_ACTIVE :
                                           RETRY_WHILE_GENERATION_ACTIVE);
    record_usb_result(error);
    note_keyboard_write_result(COMMAND_KEYBOARD, error);
    count_processed(COMMAND_KEYBOARD);
    if (error != ESP_OK) {
        finish_macro(runtime, false, true, false);
        return execute_release_all(releases, keepalive);
    }
    record_user_input_now();
    note_keyboard_changed();

    clear_automatic_releases(releases, keepalive);
    runtime->next_step++;
    runtime->next_step_at_us = esp_timer_get_time() +
        (int64_t)step->delay_ms * 1000;
    publish_macro_state(runtime);
    return false;
}

static esp_err_t send_wake_key(bool pressed, uint32_t epoch)
{
    const input_command_t key = {
        .type = COMMAND_KEYPRESS,
        .local = true,
        .epoch = epoch,
        .data.keypress = { .key = WAKE_KEY, .pressed = pressed },
    };
    esp_err_t error = submit_usb_command_with_retry(&key, RETRY_ALWAYS);
    note_keyboard_write_result(COMMAND_KEYPRESS, error);
    record_usb_result(error);
    count_processed(COMMAND_KEYPRESS);
    if (error == ESP_OK) {
        note_keyboard_changed();
    }
    return error;
}

/* Returns true when a release of all keys is still pending. */
static bool tap_wake_key(const input_command_t *command,
                         automatic_release_t releases[],
                         jetkvm_hid_keepalive_policy_state_t *keepalive)
{
    jetkvm_usb_hid_keyboard_state_t keyboard = {0};
    if (!local_epoch_is_active(command->epoch) ||
        jetkvm_usb_hid_get_keyboard_state(&keyboard) != ESP_OK ||
        (keyboard.modifier & WAKE_KEY_MODIFIER_BIT) != 0U ||
        send_wake_key(true, command->epoch) != ESP_OK) {
        return false;
    }
    if (send_wake_key(false, command->epoch) == ESP_OK) {
        return false;
    }
    return execute_release_all(releases, keepalive);
}

static void process_command(const input_command_t *command,
                            automatic_release_t releases[],
                            jetkvm_hid_keepalive_policy_state_t *keepalive)
{
    if (command->local ? !local_epoch_is_active(command->epoch) :
                         !generation_is_active(command->generation,
                                               command->epoch)) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.stale_generation_dropped++;
        portEXIT_CRITICAL(&s_state_lock);
        return;
    }

    if (command->type == COMMAND_KEEPALIVE) {
        jetkvm_hid_keepalive_decision_t decision =
            jetkvm_hid_keepalive_policy_evaluate(
                keepalive, command->generation, command->epoch,
                command->received_at_us, esp_timer_get_time());
        count_processed(command->type);
        record_keepalive_decision(decision.result);
        if (decision.result == JETKVM_HID_KEEPALIVE_ACCEPTED ||
            decision.result == JETKVM_HID_KEEPALIVE_JITTER_ADJUSTED) {
            /* This is deliberately an arrival-time deadline. If the worker
             * was delayed, the remaining extension shrinks or is already
             * expired instead of becoming worker-now + 100 ms. */
            extend_automatic_releases(releases, command->generation,
                                      command->epoch,
                                      decision.deadline_us);
        }
        return;
    }
    if (command->type == COMMAND_RELEASE_ALL ||
        command->type == COMMAND_PAUSE ||
        command->type == COMMAND_RESUME ||
        command->type == COMMAND_SHUTDOWN) {
        return;
    }

    esp_err_t error = submit_usb_command_with_retry(
        command, command->local ? RETRY_ALWAYS :
                                  RETRY_WHILE_GENERATION_ACTIVE);

    if (error == ESP_OK && (command->type == COMMAND_KEYBOARD ||
                            command->type == COMMAND_KEYPRESS)) {
        const int64_t now_us = esp_timer_get_time();
        const int64_t latency_us = now_us - command->received_at_us;
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.keyboard_write_last_us = (uint32_t)latency_us;
        if ((uint32_t)latency_us > s_ctx.stats.keyboard_write_max_us) {
            s_ctx.stats.keyboard_write_max_us = (uint32_t)latency_us;
        }
        if (latency_us > 20000) {
            s_ctx.stats.keyboard_write_slow++;
        }
        portEXIT_CRITICAL(&s_state_lock);
        jetkvm_timing_log_key(
            command->type == COMMAND_KEYBOARD ? command->data.keyboard.keys[0] :
            command->data.keypress.pressed ? command->data.keypress.key : 0U,
            now_us);
        note_keyboard_changed();
    }
    if (error == ESP_OK && command->type == COMMAND_KEYBOARD) {
        clear_automatic_releases(releases, keepalive);
    } else if (error == ESP_OK && command->type == COMMAND_KEYPRESS &&
               !is_modifier_usage(command->data.keypress.key)) {
        /* Match Go's keys-down callback: a key-state change starts a fresh
         * keepalive timing baseline while retaining other held keys. */
        jetkvm_hid_keepalive_policy_reset(keepalive);
        if (command->data.keypress.pressed) {
            arm_automatic_release(releases,
                                  command->data.keypress.key,
                                  command->generation,
                                  command->epoch,
                                  esp_timer_get_time());
        } else {
            remove_automatic_release(releases,
                                     command->data.keypress.key);
        }
    } else if (error == ESP_OK && command->type == COMMAND_KEYPRESS) {
        jetkvm_hid_keepalive_policy_reset(keepalive);
    }

    note_keyboard_write_result(command->type, error);
    record_usb_result(error);
    count_processed(command->type);
    if (error == ESP_OK) {
        record_user_input_now();
    }
}

static void drop_unstarted_macro(const macro_command_t *macro, bool failed)
{
    portENTER_CRITICAL(&s_state_lock);
    if (failed) {
        s_ctx.stats.macro_failed++;
    } else {
        s_ctx.stats.macro_cancelled++;
    }
    end_token_macro_locked(macro->action_sequence, false);
    portEXIT_CRITICAL(&s_state_lock);
    end_macro_run(macro);
}

static uint8_t keyboard_modifier(void)
{
    jetkvm_usb_hid_keyboard_state_t keyboard = {0};
    return jetkvm_usb_hid_get_keyboard_state(&keyboard) == ESP_OK ?
        keyboard.modifier : 0U;
}

static bool keyboard_is_only(uint8_t modifier)
{
    jetkvm_usb_hid_keyboard_state_t keyboard = {0};
    if (jetkvm_usb_hid_get_keyboard_state(&keyboard) != ESP_OK ||
        keyboard.modifier != modifier) {
        return false;
    }
    for (size_t i = 0U; i < sizeof(keyboard.keycodes); ++i) {
        if (keyboard.keycodes[i] != 0U) {
            return false;
        }
    }
    return true;
}

static bool accept_incoming_macro(macro_runtime_t *runtime,
                                  automatic_release_t releases[],
                                  jetkvm_hid_keepalive_policy_state_t *keepalive)
{
    if (s_incoming_macro.action_sequence <= macro_cancel_sequence() ||
        token_stop_requested(s_incoming_macro.action_sequence) ||
        !macro_is_live(&s_incoming_macro)) {
        drop_unstarted_macro(&s_incoming_macro, false);
        return false;
    }
    if (runtime->active &&
        s_incoming_macro.action_sequence <=
            runtime->command.action_sequence) {
        drop_unstarted_macro(&s_incoming_macro, false);
        return false;
    }

    if (runtime->active &&
        cancel_active_macro(runtime, true, releases, keepalive)) {
        drop_unstarted_macro(&s_incoming_macro, true);
        return true;
    }

    memset(runtime, 0, sizeof(*runtime));
    runtime->command = s_incoming_macro;
    runtime->active = true;
    runtime->layout = typing_layout();
    runtime->next_step_at_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_state_lock);
    push_macro_event_locked(true, runtime->command.run);
    publish_macro_state_locked(runtime);
    portEXIT_CRITICAL(&s_state_lock);
    return false;
}

/* Text is retired out of order only when the deferred backlog is dropped
 * behind the running text, so every reservation between the tail and the
 * highest retired end is retired once the oldest one is. */
static void free_type_text(const input_command_t *command)
{
    uint32_t offset = command->data.type_text.offset;
    uint32_t end = offset + command->data.type_text.size;
    portENTER_CRITICAL(&s_state_lock);
    if (s_ctx.type_ring_epoch == command->epoch) {
        if ((int32_t)(end - s_ctx.type_ring_retired) > 0) {
            s_ctx.type_ring_retired = end;
        }
        if (offset == s_ctx.type_ring_tail) {
            s_ctx.type_ring_tail = s_ctx.type_ring_retired;
        }
    }
    portEXIT_CRITICAL(&s_state_lock);
}

static bool waits_for_earlier_text(const macro_command_t *macro)
{
    if (!macro->after_text) {
        return false;
    }
    portENTER_CRITICAL(&s_state_lock);
    bool waits = s_ctx.type_ring_epoch == macro->text_epoch &&
                 (int32_t)(s_ctx.type_ring_tail - macro->text_head) < 0;
    portEXIT_CRITICAL(&s_state_lock);
    return waits;
}

static bool type_text_cancelled(const input_command_t *command)
{
    portENTER_CRITICAL(&s_state_lock);
    bool cancelled = s_ctx.type_cancel_sequence >
                     command->data.type_text.sequence;
    portEXIT_CRITICAL(&s_state_lock);
    return cancelled;
}

static void start_typing(type_runtime_t *typing,
                         const input_command_t *command)
{
    if (type_text_cancelled(command)) {
        free_type_text(command);
        return;
    }
    if (!generation_is_active(command->generation, command->epoch)) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.stale_generation_dropped++;
        portEXIT_CRITICAL(&s_state_lock);
        free_type_text(command);
        return;
    }
    memset(typing, 0, sizeof(*typing));
    typing->active = true;
    typing->command = *command;
}

static void finish_typing(type_runtime_t *typing)
{
    if (typing->active) {
        free_type_text(&typing->command);
    }
    typing->active = false;
    typing->started = false;
}

static bool stop_typing(type_runtime_t *typing,
                        automatic_release_t releases[],
                        jetkvm_hid_keepalive_policy_state_t *keepalive)
{
    bool started = typing->started;
    input_command_t clear = {
        .type = COMMAND_KEYBOARD,
        .generation = typing->command.generation,
        .epoch = typing->command.epoch,
        .data.keyboard.modifier = typing->held,
    };
    finish_typing(typing);
    if (!started || keyboard_is_only(clear.data.keyboard.modifier)) {
        return false;
    }
    esp_err_t error = submit_usb_command_with_retry(&clear, RETRY_ALWAYS);
    note_keyboard_write_result(COMMAND_KEYBOARD, error);
    if (error == ESP_OK) {
        note_keyboard_changed();
        clear_automatic_releases(releases, keepalive);
    }
    record_usb_result(error);
    count_processed(COMMAND_KEYBOARD);
    return error == ESP_OK ? false : execute_release_all(releases, keepalive);
}

static size_t type_window(const type_runtime_t *typing, uint8_t *window,
                          bool *complete, bool *live)
{
    const input_command_t *command = &typing->command;
    size_t size = 0U;
    portENTER_CRITICAL(&s_state_lock);
    *live = s_ctx.type_ring_epoch == command->epoch;
    if (*live) {
        size = command->data.type_text.size - typing->read;
        if (size > TYPE_WINDOW_BYTES) {
            size = TYPE_WINDOW_BYTES;
        }
        for (size_t i = 0U; i < size; ++i) {
            window[i] = s_type_ring[
                (command->data.type_text.offset + typing->read + i) &
                (JETKVM_HID_INPUT_TYPE_TEXT_RING_BYTES - 1U)];
        }
        *complete = typing->read + size == command->data.type_text.size;
    }
    portEXIT_CRITICAL(&s_state_lock);
    return size;
}

static bool refill_typing(type_runtime_t *typing)
{
    const jetkvm_keyboard_layout_t *layout = typing->layout;
    typing->step_count = 0U;
    typing->next_step = 0U;
    while (typing->step_count == 0U) {
        uint8_t window[TYPE_WINDOW_BYTES];
        bool complete = false;
        bool live = false;
        size_t size = type_window(typing, window, &complete, &live);
        uint32_t character = 0U;
        size_t length = jetkvm_keyboard_text_next(
            window, size, complete, &typing->after_cr, &character);
        if (length == 0U && size != 0U) {
            length = jetkvm_keyboard_text_next(
                window, size, true, &typing->after_cr, &character);
        }
        if (!live || length == 0U) {
            return false;
        }
        typing->read += (uint32_t)length;
        if (character != 0U) {
            typing->step_count = (uint8_t)character_steps(
                layout, character, typing->held,
                typing->command.data.type_text.delay_ms, typing->steps);
        }
    }
    return true;
}

static bool process_typing_due(type_runtime_t *typing,
                               automatic_release_t releases[],
                               jetkvm_hid_keepalive_policy_state_t *keepalive)
{
    const input_command_t *source = &typing->command;
    if (type_text_cancelled(source)) {
        return false;
    }
    if (!generation_is_active(source->generation, source->epoch) ||
        (typing->next_step >= typing->step_count &&
         !refill_typing(typing))) {
        finish_typing(typing);
        return false;
    }
    const jetkvm_hidrpc_macro_step_t *step =
        &typing->steps[typing->next_step];
    input_command_t command = {
        .type = COMMAND_KEYBOARD,
        .generation = source->generation,
        .epoch = source->epoch,
        .type_action_sequence = source->data.type_text.sequence,
        .data.keyboard.modifier = step->modifier,
    };
    memcpy(command.data.keyboard.keys, step->keys,
           sizeof(command.data.keyboard.keys));
    esp_err_t error = submit_usb_command_with_retry(
        &command, RETRY_WHILE_GENERATION_ACTIVE);
    record_usb_result(error);
    note_keyboard_write_result(COMMAND_KEYBOARD, error);
    count_processed(COMMAND_KEYBOARD);
    if (error != ESP_OK && type_text_cancelled(source)) {
        return false;
    }
    if (error != ESP_OK) {
        finish_typing(typing);
        return execute_release_all(releases, keepalive);
    }
    record_user_input_now();
    note_keyboard_changed();
    clear_automatic_releases(releases, keepalive);
    typing->next_step++;
    typing->next_step_at_us = esp_timer_get_time() +
        (int64_t)step->delay_ms * 1000;
    return false;
}

static bool waits_for_paste(const input_command_t *command)
{
    if (command->order == 0U) {
        return false;
    }
    portENTER_CRITICAL(&s_state_lock);
    bool waits = s_ctx.paste.buffer != NULL &&
                 s_ctx.paste.sequence > s_ctx.macro_cancel_sequence &&
                 s_ctx.paste.sequence < command->order;
    portEXIT_CRITICAL(&s_state_lock);
    return waits;
}

static bool waits_for_typing(command_type_t type)
{
    return type == COMMAND_KEYBOARD || type == COMMAND_KEYPRESS ||
           type == COMMAND_TYPE_TEXT || type == COMMAND_WAKE_KEY;
}

typedef struct {
    input_command_t commands[DEFERRED_KEYBOARD_LENGTH];
    size_t head;
    size_t count;
} deferred_input_t;

static EXT_RAM_BSS_ATTR deferred_input_t s_deferred_input;

static bool waits_for_earlier_keys(const deferred_input_t *deferred,
                                   const macro_command_t *macro)
{
    if (!macro->paste || deferred->count == 0U) {
        return false;
    }
    uint32_t order = deferred->commands[deferred->head].order;
    return order != 0U && order < macro->action_sequence;
}

static void drop_deferred_input(deferred_input_t *deferred)
{
    for (; deferred->count != 0U; --deferred->count) {
        const input_command_t *command = &deferred->commands[deferred->head];
        if (command->type == COMMAND_TYPE_TEXT) {
            free_type_text(command);
        }
        deferred->head = (deferred->head + 1U) % DEFERRED_KEYBOARD_LENGTH;
    }
}

static void bridge_worker(void *ctx)
{
    (void)ctx;
    automatic_release_t releases[AUTO_RELEASE_SLOTS] = {0};
    jetkvm_hid_keepalive_policy_state_t keepalive = {0};
    macro_runtime_t macro = {0};
    type_runtime_t typing = {0};
    deferred_input_t *deferred = &s_deferred_input;
    deferred->head = 0U;
    deferred->count = 0U;
    bool release_pending = false;
    bool worker_paused = false;
    int64_t release_retry_at_us = 0;

    for (;;) {
        if (worker_paused) {
            input_command_t paused_command = {0};
            if (xQueueReceive(s_ctx.queue, &paused_command,
                              portMAX_DELAY) != pdTRUE) {
                continue;
            }
            if (paused_command.type == COMMAND_SHUTDOWN) {
                break;
            }
            if (paused_command.type == COMMAND_PAUSE) {
                portENTER_CRITICAL(&s_state_lock);
                s_ctx.worker_paused = true;
                s_ctx.pause_result = ESP_OK;
                s_ctx.pause_ack_token = paused_command.barrier_token;
                portEXIT_CRITICAL(&s_state_lock);
                xSemaphoreGive(s_ctx.pause_done);
                continue;
            }
            if (paused_command.type == COMMAND_RESUME) {
                bool resume_release_pending =
                    execute_release_all(releases, &keepalive);
                portENTER_CRITICAL(&s_state_lock);
                s_ctx.resume_result = resume_release_pending ? ESP_FAIL :
                                                              ESP_OK;
                s_ctx.resume_ack_token = paused_command.barrier_token;
                if (!resume_release_pending) {
                    s_ctx.worker_paused = false;
                }
                portEXIT_CRITICAL(&s_state_lock);
                if (!resume_release_pending) {
                    release_pending = false;
                    release_retry_at_us = 0;
                    worker_paused = false;
                }
                xSemaphoreGive(s_ctx.resume_done);
            }
            /* No other command may touch USB while the pause barrier is
             * closed. Generation changes update state without queueing. */
            continue;
        }

        portENTER_CRITICAL(&s_state_lock);
        bool overflow_release = s_ctx.overflow_release;
        s_ctx.overflow_release = false;
        portEXIT_CRITICAL(&s_state_lock);
        if (overflow_release) {
            release_pending = execute_release_all(releases, &keepalive);
            release_retry_at_us = 0;
        }
        int64_t now_us = esp_timer_get_time();
        if (macro.active &&
            (macro_cancel_sequence() > macro.command.action_sequence ||
             token_stop_requested(macro.command.action_sequence) ||
             !macro_is_live(&macro.command))) {
            if (cancel_active_macro(&macro, false, releases, &keepalive)) {
                release_pending = true;
                release_retry_at_us = esp_timer_get_time() +
                    (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000;
            }
            now_us = esp_timer_get_time();
        }
        if (typing.active &&
            !generation_is_active(typing.command.generation,
                                  typing.command.epoch)) {
            finish_typing(&typing);
        }
        if (typing.active && type_text_cancelled(&typing.command)) {
            if (stop_typing(&typing, releases, &keepalive)) {
                release_pending = true;
                release_retry_at_us = esp_timer_get_time() +
                    (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000;
            }
            now_us = esp_timer_get_time();
        }
        if (release_pending && now_us >= release_retry_at_us) {
            release_pending = execute_release_all(releases, &keepalive);
            release_retry_at_us = release_pending ?
                esp_timer_get_time() +
                    (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000 :
                0;
            now_us = esp_timer_get_time();
        }
        if (!release_pending) {
            release_pending = process_expired_releases(
                releases, &keepalive, now_us);
            if (release_pending) {
                release_retry_at_us = esp_timer_get_time() +
                    (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000;
            }
        }

        input_command_t command = {0};
        bool have_command = false;
        if (!typing.active && deferred->count != 0U &&
            !waits_for_paste(&deferred->commands[deferred->head])) {
            command = deferred->commands[deferred->head];
            deferred->head = (deferred->head + 1U) % DEFERRED_KEYBOARD_LENGTH;
            deferred->count--;
            have_command = true;
        } else if (xQueueReceive(s_ctx.queue, &command, 0) == pdTRUE) {
            have_command = !waits_for_typing(command.type) ||
                           (!typing.active && deferred->count == 0U &&
                            !waits_for_paste(&command));
            if (!have_command &&
                deferred->count == DEFERRED_KEYBOARD_LENGTH) {
                uint32_t order = deferred->commands[deferred->head].order;
                portENTER_CRITICAL(&s_state_lock);
                s_ctx.stats.queue_full_dropped += deferred->count;
                portEXIT_CRITICAL(&s_state_lock);
                drop_deferred_input(deferred);
                deferred->commands[deferred->head] = (input_command_t){
                    .type = COMMAND_KEYBOARD,
                    .local = command.local,
                    .generation = command.generation,
                    .epoch = command.epoch,
                    .order = order,
                    .received_at_us = command.received_at_us,
                };
                deferred->count = 1U;
            }
            if (!have_command) {
                deferred->commands[(deferred->head + deferred->count) %
                                   DEFERRED_KEYBOARD_LENGTH] = command;
                deferred->count++;
            }
        }
        if (have_command) {
            if (command.type == COMMAND_SHUTDOWN ||
                command.type == COMMAND_PAUSE) {
                finish_typing(&typing);
                drop_deferred_input(deferred);
            }
            if (command.type == COMMAND_SHUTDOWN) {
                if (macro.active) {
                    (void)cancel_active_macro(
                        &macro, false, releases, &keepalive);
                }
                (void)execute_release_all(releases, &keepalive);
                break;
            }
            if (command.type == COMMAND_PAUSE) {
                if (macro.active) {
                    (void)cancel_active_macro(
                        &macro, false, releases, &keepalive);
                }
                (void)execute_release_all(releases, &keepalive);
                clear_automatic_releases(releases, &keepalive);
                release_pending = false;
                release_retry_at_us = 0;
                worker_paused = true;
                portENTER_CRITICAL(&s_state_lock);
                s_ctx.worker_paused = true;
                s_ctx.pause_result = ESP_OK;
                s_ctx.pause_ack_token = command.barrier_token;
                portEXIT_CRITICAL(&s_state_lock);
                xSemaphoreGive(s_ctx.pause_done);
                continue;
            }
            if (command.type == COMMAND_RESUME) {
                bool resume_release_pending =
                    execute_release_all(releases, &keepalive);
                release_pending = resume_release_pending;
                portENTER_CRITICAL(&s_state_lock);
                s_ctx.resume_result = resume_release_pending ? ESP_FAIL :
                                                              ESP_OK;
                s_ctx.resume_ack_token = command.barrier_token;
                s_ctx.worker_paused = resume_release_pending;
                portEXIT_CRITICAL(&s_state_lock);
                xSemaphoreGive(s_ctx.resume_done);
                if (resume_release_pending) {
                    worker_paused = true;
                }
                continue;
            }
            if (command.type == COMMAND_RELEASE_ALL) {
                release_pending = execute_release_all(releases, &keepalive);
                release_retry_at_us = release_pending ?
                    esp_timer_get_time() +
                        (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000 :
                    0;
            } else {
                if (release_pending) {
                    /* A resumed host must observe the old all-up state before
                     * any new generation is allowed to press a key/button. */
                    release_pending =
                        execute_release_all(releases, &keepalive);
                    release_retry_at_us = release_pending ?
                        esp_timer_get_time() +
                            (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000 :
                        0;
                }
                if (release_pending) {
                    portENTER_CRITICAL(&s_state_lock);
                    s_ctx.stats.release_blocked_dropped++;
                    portEXIT_CRITICAL(&s_state_lock);
                    if (command.type == COMMAND_TYPE_TEXT) {
                        free_type_text(&command);
                    }
                } else if (command.type == COMMAND_TYPE_TEXT) {
                    start_typing(&typing, &command);
                } else if (command.type == COMMAND_WAKE_KEY) {
                    release_pending =
                        tap_wake_key(&command, releases, &keepalive);
                    release_retry_at_us = release_pending ?
                        esp_timer_get_time() +
                            (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000 :
                        0;
                } else {
                    process_command(&command, releases, &keepalive);
                }
            }
        }

        if (!release_pending &&
            uxQueueMessagesWaiting(s_ctx.macro_queue) != 0U) {
            xSemaphoreTake(s_ctx.macro_mutex, portMAX_DELAY);
            BaseType_t received = xQueueReceive(
                s_ctx.macro_queue, &s_incoming_macro, 0);
            if (received == pdTRUE &&
                (typing.started || waits_for_earlier_text(&s_incoming_macro) ||
                 waits_for_earlier_keys(deferred, &s_incoming_macro)) &&
                macro_is_live(&s_incoming_macro) &&
                s_incoming_macro.action_sequence > macro_cancel_sequence()) {
                (void)xQueueOverwrite(s_ctx.macro_queue, &s_incoming_macro);
                received = pdFALSE;
            }
            if (received == pdTRUE) {
                portENTER_CRITICAL(&s_state_lock);
                s_ctx.macro_starting = true;
                portEXIT_CRITICAL(&s_state_lock);
            }
            xSemaphoreGive(s_ctx.macro_mutex);
            if (received == pdTRUE) {
                release_pending = accept_incoming_macro(
                    &macro, releases, &keepalive);
                portENTER_CRITICAL(&s_state_lock);
                s_ctx.macro_starting = false;
                portEXIT_CRITICAL(&s_state_lock);
                release_retry_at_us = release_pending ?
                    esp_timer_get_time() +
                        (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000 :
                    0;
            }
        }

        if (typing.active && !typing.started && !macro.active) {
            typing.started = true;
            typing.held = keyboard_modifier();
            typing.layout = typing_layout();
            typing.next_step_at_us = esp_timer_get_time();
        }
        if (macro.active && macro.paste_waiting && paste_has_news(&macro)) {
            macro.paste_waiting = false;
        }

        now_us = esp_timer_get_time();
        if (!release_pending && typing.started &&
            typing.next_step_at_us <= now_us) {
            release_pending = process_typing_due(
                &typing, releases, &keepalive);
            release_retry_at_us = release_pending ?
                esp_timer_get_time() +
                    (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000 :
                0;
            continue;
        }
        if (!release_pending && macro_is_due(&macro, now_us)) {
            release_pending = process_macro_due(
                &macro, releases, &keepalive, now_us);
            release_retry_at_us = release_pending ?
                esp_timer_get_time() +
                    (int64_t)RELEASE_RETRY_INTERVAL_MS * 1000 :
                0;
            continue;
        }

        TickType_t wait = next_automatic_release_wait(releases, now_us);
        TickType_t macro_wait = next_macro_wait(&macro, now_us);
        if (macro_wait < wait) {
            wait = macro_wait;
        }
        if (typing.started) {
            TickType_t typing_wait = deadline_remaining_ticks(
                typing.next_step_at_us);
            if (typing_wait < wait) {
                wait = typing_wait;
            }
        }
        if ((!typing.active && deferred->count != 0U &&
             !waits_for_paste(&deferred->commands[deferred->head])) ||
            uxQueueMessagesWaiting(s_ctx.queue) != 0U) {
            wait = 0;
        }
        if (release_pending) {
            uint64_t remaining_ms = release_retry_at_us > now_us ?
                (uint64_t)(release_retry_at_us - now_us + 999) / 1000U :
                1U;
            wait = pdMS_TO_TICKS(remaining_ms);
            if (wait == 0) {
                wait = 1;
            }
        }
        (void)ulTaskNotifyTake(pdFALSE, wait);
    }

    portENTER_CRITICAL(&s_state_lock);
    s_ctx.worker_task = NULL;
    s_ctx.worker_paused = false;
    portEXIT_CRITICAL(&s_state_lock);
    xSemaphoreGive(s_ctx.worker_done);
#ifdef CONFIG_SPIRAM
    vTaskDeleteWithCaps(NULL);
#else
    vTaskDelete(NULL);
#endif
}

static void led_callback(uint8_t leds, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&s_state_lock);
    if (s_ctx.usb_available) {
        s_ctx.keyboard_leds = leds;
        s_ctx.stats.led_updates++;
    }
    portEXIT_CRITICAL(&s_state_lock);
}

static esp_err_t priority_flush_command(command_type_t type)
{
    input_command_t command = {.type = type};
    if (xQueueReset(s_ctx.queue) != pdPASS ||
        xQueueSendToFront(s_ctx.queue, &command, 0) != pdTRUE) {
        return ESP_FAIL;
    }
    notify_worker();
    return ESP_OK;
}

static esp_err_t worker_usb_barrier(command_type_t type, int64_t deadline_us)
{
    SemaphoreHandle_t done = type == COMMAND_PAUSE ? s_ctx.pause_done :
                                                     s_ctx.resume_done;
    if (done == NULL || (type != COMMAND_PAUSE && type != COMMAND_RESUME)) {
        return ESP_ERR_INVALID_ARG;
    }
    while (xSemaphoreTake(done, 0) == pdTRUE) {
    }
    uint32_t token;
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.barrier_sequence++;
    if (s_ctx.barrier_sequence == 0U) {
        s_ctx.barrier_sequence++;
    }
    token = s_ctx.barrier_sequence;
    if (type == COMMAND_PAUSE) {
        s_ctx.pause_result = ESP_ERR_INVALID_STATE;
        s_ctx.pause_ack_token = 0U;
    } else {
        s_ctx.resume_result = ESP_ERR_INVALID_STATE;
        s_ctx.resume_ack_token = 0U;
    }
    portEXIT_CRITICAL(&s_state_lock);

    input_command_t command = {
        .type = type,
        .barrier_token = token,
    };
    if (xQueueReset(s_ctx.queue) != pdPASS ||
        xQueueSendToFront(s_ctx.queue, &command, 0) != pdTRUE) {
        return ESP_FAIL;
    }
    notify_worker();

    for (;;) {
        TickType_t wait = deadline_remaining_ticks(deadline_us);
        if (wait == 0) {
            return ESP_ERR_TIMEOUT;
        }
        if (xSemaphoreTake(done, wait) != pdTRUE) {
            return ESP_ERR_TIMEOUT;
        }
        portENTER_CRITICAL(&s_state_lock);
        uint32_t ack_token = type == COMMAND_PAUSE ?
            s_ctx.pause_ack_token : s_ctx.resume_ack_token;
        esp_err_t error = type == COMMAND_PAUSE ? s_ctx.pause_result :
                                                   s_ctx.resume_result;
        portEXIT_CRITICAL(&s_state_lock);
        if (ack_token == token) {
            return error;
        }
    }
}

static void discard_pending_macro(void)
{
    if (s_ctx.macro_queue == NULL || s_ctx.macro_mutex == NULL) {
        return;
    }
    xSemaphoreTake(s_ctx.macro_mutex, portMAX_DELAY);
    BaseType_t received = xQueueReceive(
        s_ctx.macro_queue, &s_discarded_macro, 0);
    xSemaphoreGive(s_ctx.macro_mutex);
    if (received == pdTRUE) {
        drop_unstarted_macro(&s_discarded_macro, false);
    }
}

static esp_err_t discard_pending_macro_until(int64_t deadline_us)
{
    if (s_ctx.macro_queue == NULL || s_ctx.macro_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    TickType_t wait = deadline_remaining_ticks(deadline_us);
    if (wait == 0 || xSemaphoreTake(s_ctx.macro_mutex, wait) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    BaseType_t received = xQueueReceive(
        s_ctx.macro_queue, &s_discarded_macro, 0);
    xSemaphoreGive(s_ctx.macro_mutex);
    if (received == pdTRUE) {
        drop_unstarted_macro(&s_discarded_macro, false);
    }
    return ESP_OK;
}

esp_err_t jetkvm_hid_input_init(void)
{
    jetkvm_usb_hid_state_t usb = {0};
    esp_err_t error = jetkvm_usb_hid_get_state(&usb);
    if (error != ESP_OK || !usb.initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_state_lock);
    if (s_ctx.initialized || s_ctx.initializing || s_ctx.stopping) {
        portEXIT_CRITICAL(&s_state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_ctx.initializing = true;
    portEXIT_CRITICAL(&s_state_lock);

    if (s_ctx.queue == NULL) {
        s_ctx.queue = xQueueCreateStatic(
            JETKVM_HID_INPUT_QUEUE_LENGTH, sizeof(input_command_t),
            s_queue_storage, &s_queue_control);
        s_ctx.macro_queue = xQueueCreateStatic(
            MACRO_QUEUE_LENGTH, sizeof(macro_command_t),
            s_macro_queue_storage, &s_macro_queue_control);
        s_ctx.worker_done =
            xSemaphoreCreateBinaryStatic(&s_worker_done_storage);
        s_ctx.pause_done =
            xSemaphoreCreateBinaryStatic(&s_pause_done_storage);
        s_ctx.resume_done =
            xSemaphoreCreateBinaryStatic(&s_resume_done_storage);
        s_ctx.admin_mutex =
            xSemaphoreCreateMutexStatic(&s_admin_mutex_storage);
        s_ctx.macro_mutex =
            xSemaphoreCreateMutexStatic(&s_macro_mutex_storage);
    }
    if (s_ctx.queue == NULL || s_ctx.macro_queue == NULL ||
        s_ctx.worker_done == NULL || s_ctx.pause_done == NULL ||
        s_ctx.resume_done == NULL ||
        s_ctx.admin_mutex == NULL || s_ctx.macro_mutex == NULL) {
        error = ESP_ERR_NO_MEM;
        goto fail;
    }

    xQueueReset(s_ctx.queue);
    xQueueReset(s_ctx.macro_queue);
    while (xSemaphoreTake(s_ctx.worker_done, 0) == pdTRUE) {
    }
    while (xSemaphoreTake(s_ctx.pause_done, 0) == pdTRUE) {
    }
    while (xSemaphoreTake(s_ctx.resume_done, 0) == pdTRUE) {
    }
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.pause_result = ESP_ERR_INVALID_STATE;
    s_ctx.resume_result = ESP_ERR_INVALID_STATE;
    portEXIT_CRITICAL(&s_state_lock);
    error = jetkvm_usb_hid_set_led_callback(led_callback, NULL);
    if (error != ESP_OK) {
        goto fail;
    }

    TaskHandle_t worker = NULL;
#ifdef CONFIG_SPIRAM
    BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        bridge_worker, BRIDGE_TASK_NAME, BRIDGE_TASK_STACK_SIZE, NULL,
        BRIDGE_TASK_PRIORITY, &worker, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    BaseType_t created = xTaskCreatePinnedToCore(
        bridge_worker, BRIDGE_TASK_NAME, BRIDGE_TASK_STACK_SIZE, NULL,
        BRIDGE_TASK_PRIORITY, &worker, 0);
#endif
    if (created != pdPASS) {
        jetkvm_usb_hid_set_led_callback(NULL, NULL);
        error = ESP_ERR_NO_MEM;
        goto fail;
    }

    portENTER_CRITICAL(&s_state_lock);
    s_ctx.worker_task = worker;
    s_ctx.initialized = true;
    s_ctx.initializing = false;
    s_ctx.stopping = false;
    s_ctx.usb_available = true;
    s_ctx.worker_paused = false;
    s_ctx.accepting_input = false;
    s_ctx.active_generation = 0U;
    s_ctx.active_epoch = 1U;
    s_ctx.submitted_absolute_buttons = 0U;
    s_ctx.submitted_relative_buttons = 0U;
    memset(&s_ctx.stats, 0, sizeof(s_ctx.stats));
    s_ctx.macro_action_sequence = 0U;
    s_ctx.macro_cancel_sequence = 0U;
    s_ctx.type_cancel_sequence = 0U;
    s_ctx.mailbox_sequence = 0U;
    s_ctx.token_run = 0U;
    s_ctx.token_state = JETKVM_HID_INPUT_TOKEN_MACRO_STOPPED;
    s_ctx.token_stop = false;
    s_ctx.macro_active = false;
    s_ctx.macro_starting = false;
    s_ctx.macro_run = 0U;
    s_ctx.type_ring_epoch = 0U;
    s_ctx.macro_step_index = 0U;
    s_ctx.macro_step_count = 0U;
    s_ctx.macro_state_revision = 0U;
    s_ctx.last_user_input_us = esp_timer_get_time();
    portEXIT_CRITICAL(&s_state_lock);
    return ESP_OK;

fail:
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.initializing = false;
    portEXIT_CRITICAL(&s_state_lock);
    return error;
}

esp_err_t jetkvm_hid_input_deinit(void)
{
    if (s_ctx.admin_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_ctx.admin_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_state_lock);
    if (!s_ctx.initialized || s_ctx.stopping) {
        portEXIT_CRITICAL(&s_state_lock);
        xSemaphoreGive(s_ctx.admin_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    s_ctx.stopping = true;
    s_ctx.usb_available = false;
    s_ctx.accepting_input = false;
    s_ctx.active_generation = 0U;
    s_ctx.active_epoch++;
    s_ctx.submitted_absolute_buttons = 0U;
    s_ctx.submitted_relative_buttons = 0U;
    s_ctx.macro_cancel_sequence = next_macro_action_sequence_locked();
    s_ctx.stats.release_requests++;
    portEXIT_CRITICAL(&s_state_lock);

    discard_pending_macro();
    esp_err_t error = priority_flush_command(COMMAND_SHUTDOWN);
    xSemaphoreGive(s_ctx.admin_mutex);
    if (error != ESP_OK) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stopping = false;
        portEXIT_CRITICAL(&s_state_lock);
        return error;
    }

    xSemaphoreTake(s_ctx.worker_done, portMAX_DELAY);
    jetkvm_usb_hid_set_led_callback(NULL, NULL);
    xQueueReset(s_ctx.queue);
    xQueueReset(s_ctx.macro_queue);
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.initialized = false;
    s_ctx.stopping = false;
    s_ctx.usb_available = false;
    s_ctx.worker_paused = false;
    s_ctx.keyboard_leds = 0U;
    s_ctx.macro_active = false;
    uint8_t *released = release_paste_locked(s_ctx.paste.sequence);
    portEXIT_CRITICAL(&s_state_lock);
    paste_free(released);
    return ESP_OK;
}

esp_err_t jetkvm_hid_input_set_usb_available(bool available)
{
    if (s_ctx.admin_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const int64_t deadline_us = esp_timer_get_time() +
        (int64_t)USB_TRANSITION_TIMEOUT_MS * 1000;
    if (available) {
        jetkvm_usb_hid_state_t usb = {0};
        if (jetkvm_usb_hid_get_state(&usb) != ESP_OK || !usb.initialized) {
            return ESP_ERR_INVALID_STATE;
        }
    }

    const TickType_t timeout = deadline_remaining_ticks(deadline_us);
    if (timeout == 0) {
        return ESP_ERR_TIMEOUT;
    }
    if (xSemaphoreTake(s_ctx.admin_mutex, timeout) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    portENTER_CRITICAL(&s_state_lock);
    if (!s_ctx.initialized || s_ctx.stopping) {
        portEXIT_CRITICAL(&s_state_lock);
        xSemaphoreGive(s_ctx.admin_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    const uint32_t generation = s_ctx.active_generation;
    const bool already_stable = available ?
        (s_ctx.usb_available && !s_ctx.worker_paused &&
         (generation == 0U || s_ctx.accepting_input)) :
        (!s_ctx.usb_available && s_ctx.worker_paused);
    if (already_stable) {
        portEXIT_CRITICAL(&s_state_lock);
        xSemaphoreGive(s_ctx.admin_mutex);
        return ESP_OK;
    }
    /* Keep the public gate closed until the worker has crossed the matching
     * pause/resume barrier. The active generation itself is deliberately
     * preserved and may still be replaced by a peer after this call. */
    s_ctx.usb_available = false;
    s_ctx.accepting_input = false;
    s_ctx.active_epoch++;
    s_ctx.submitted_absolute_buttons = 0U;
    s_ctx.submitted_relative_buttons = 0U;
    s_ctx.macro_cancel_sequence = next_macro_action_sequence_locked();
    s_ctx.stats.release_requests++;
    portEXIT_CRITICAL(&s_state_lock);

    esp_err_t error = discard_pending_macro_until(deadline_us);
    if (error != ESP_OK) {
        xSemaphoreGive(s_ctx.admin_mutex);
        return error;
    }
    if (available) {
        esp_err_t callback_error =
            jetkvm_usb_hid_set_led_callback(led_callback, NULL);
        if (callback_error != ESP_OK) {
            xSemaphoreGive(s_ctx.admin_mutex);
            return callback_error;
        }
    }
    error = worker_usb_barrier(
        available ? COMMAND_RESUME : COMMAND_PAUSE, deadline_us);
    portENTER_CRITICAL(&s_state_lock);
    const bool barrier_state_matches = available ? !s_ctx.worker_paused :
                                                   s_ctx.worker_paused;
    if (error == ESP_OK && !barrier_state_matches) {
        error = ESP_ERR_INVALID_STATE;
    }
    if (available && error == ESP_OK && s_ctx.initialized &&
        !s_ctx.stopping && !s_ctx.worker_paused) {
        s_ctx.usb_available = true;
        if (generation != 0U && s_ctx.active_generation == generation) {
            s_ctx.accepting_input = true;
        }
    } else {
        s_ctx.usb_available = false;
        s_ctx.accepting_input = false;
    }
    if (!available && error == ESP_OK) {
        /* The device is about to detach; there is no meaningful retry once
         * the worker has proven it will no longer touch the USB core. */
        s_ctx.stats.release_pending = false;
        s_ctx.keyboard_leds = 0U;
        s_ctx.stats.led_updates++;
    }
    portEXIT_CRITICAL(&s_state_lock);

    if (!available && error == ESP_OK) {
        (void)jetkvm_usb_hid_set_led_callback(NULL, NULL);
    } else if (available && error == ESP_OK) {
        portENTER_CRITICAL(&s_state_lock);
        uint64_t led_revision = s_ctx.stats.led_updates;
        portEXIT_CRITICAL(&s_state_lock);
        jetkvm_usb_hid_state_t usb = {0};
        if (jetkvm_usb_hid_get_state(&usb) == ESP_OK) {
            portENTER_CRITICAL(&s_state_lock);
            if (s_ctx.usb_available &&
                s_ctx.stats.led_updates == led_revision &&
                s_ctx.keyboard_leds != usb.keyboard_leds) {
                s_ctx.keyboard_leds = usb.keyboard_leds;
                s_ctx.stats.led_updates++;
            }
            portEXIT_CRITICAL(&s_state_lock);
        }
    }
    xSemaphoreGive(s_ctx.admin_mutex);
    return error;
}

esp_err_t jetkvm_hid_input_set_active_generation(uint32_t generation)
{
    if (generation == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_ctx.admin_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_ctx.admin_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_state_lock);
    if (!s_ctx.initialized || s_ctx.stopping) {
        portEXIT_CRITICAL(&s_state_lock);
        xSemaphoreGive(s_ctx.admin_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_ctx.accepting_input && s_ctx.active_generation == generation) {
        portEXIT_CRITICAL(&s_state_lock);
        xSemaphoreGive(s_ctx.admin_mutex);
        return ESP_OK;
    }
    s_ctx.accepting_input = false;
    s_ctx.active_generation = generation;
    s_ctx.active_epoch++;
    s_ctx.submitted_absolute_buttons = 0U;
    s_ctx.submitted_relative_buttons = 0U;
    s_ctx.macro_cancel_sequence = next_macro_action_sequence_locked();
    s_ctx.stats.generation_changes++;
    s_ctx.stats.release_requests++;
    const bool usb_available = s_ctx.usb_available;
    portEXIT_CRITICAL(&s_state_lock);

    discard_pending_macro();
    if (!usb_available) {
        xSemaphoreGive(s_ctx.admin_mutex);
        return ESP_OK;
    }
    esp_err_t error = priority_flush_command(COMMAND_RELEASE_ALL);
    portENTER_CRITICAL(&s_state_lock);
    if (error == ESP_OK && s_ctx.initialized && !s_ctx.stopping &&
        s_ctx.usb_available &&
        s_ctx.active_generation == generation) {
        s_ctx.accepting_input = true;
    }
    portEXIT_CRITICAL(&s_state_lock);
    xSemaphoreGive(s_ctx.admin_mutex);
    return error;
}

esp_err_t jetkvm_hid_input_invalidate_generation(uint32_t generation)
{
    if (generation == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_ctx.admin_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_ctx.admin_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_state_lock);
    if (!s_ctx.initialized || s_ctx.stopping) {
        portEXIT_CRITICAL(&s_state_lock);
        xSemaphoreGive(s_ctx.admin_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_ctx.active_generation != generation) {
        portEXIT_CRITICAL(&s_state_lock);
        xSemaphoreGive(s_ctx.admin_mutex);
        return ESP_OK;
    }
    s_ctx.accepting_input = false;
    s_ctx.active_generation = 0U;
    s_ctx.active_epoch++;
    s_ctx.submitted_absolute_buttons = 0U;
    s_ctx.submitted_relative_buttons = 0U;
    s_ctx.macro_cancel_sequence = next_macro_action_sequence_locked();
    s_ctx.stats.generation_changes++;
    s_ctx.stats.release_requests++;
    const bool usb_available = s_ctx.usb_available;
    portEXIT_CRITICAL(&s_state_lock);

    discard_pending_macro();
    esp_err_t error = usb_available ?
        priority_flush_command(COMMAND_RELEASE_ALL) : ESP_OK;
    xSemaphoreGive(s_ctx.admin_mutex);
    return error;
}

esp_err_t jetkvm_hid_input_release_all(void)
{
    if (s_ctx.admin_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_ctx.admin_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_state_lock);
    if (!s_ctx.initialized || s_ctx.stopping) {
        portEXIT_CRITICAL(&s_state_lock);
        xSemaphoreGive(s_ctx.admin_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    const uint32_t generation = s_ctx.active_generation;
    s_ctx.accepting_input = false;
    s_ctx.active_epoch++;
    s_ctx.submitted_absolute_buttons = 0U;
    s_ctx.submitted_relative_buttons = 0U;
    s_ctx.macro_cancel_sequence = next_macro_action_sequence_locked();
    s_ctx.stats.release_requests++;
    const bool usb_available = s_ctx.usb_available;
    portEXIT_CRITICAL(&s_state_lock);

    discard_pending_macro();
    esp_err_t error = usb_available ?
        priority_flush_command(COMMAND_RELEASE_ALL) : ESP_OK;
    portENTER_CRITICAL(&s_state_lock);
    if (error == ESP_OK && s_ctx.initialized && !s_ctx.stopping &&
        s_ctx.usb_available &&
        generation != 0U && s_ctx.active_generation == generation) {
        s_ctx.accepting_input = true;
    }
    portEXIT_CRITICAL(&s_state_lock);
    xSemaphoreGive(s_ctx.admin_mutex);
    return error;
}

static bool copy_event_to_command(const jetkvm_hidrpc_event_t *event,
                                  input_command_t *command)
{
    switch (event->type) {
    case JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT:
        command->type = COMMAND_KEYBOARD;
        command->data.keyboard = event->data.keyboard;
        return true;
    case JETKVM_HIDRPC_EVENT_KEYPRESS_REPORT:
        if (event->data.keypress.key == 0U) {
            return false;
        }
        command->type = COMMAND_KEYPRESS;
        command->data.keypress = event->data.keypress;
        return true;
    case JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT:
        command->type = COMMAND_ABSOLUTE_MOUSE;
        command->data.absolute_mouse = event->data.abs_mouse;
        return true;
    case JETKVM_HIDRPC_EVENT_REL_MOUSE_REPORT:
        command->type = COMMAND_RELATIVE_MOUSE;
        command->data.relative_mouse = event->data.rel_mouse;
        return true;
    case JETKVM_HIDRPC_EVENT_WHEEL_REPORT:
        command->type = COMMAND_WHEEL;
        command->data.wheel = event->data.wheel;
        return true;
    case JETKVM_HIDRPC_EVENT_KEYPRESS_KEEPALIVE_REPORT:
        command->type = COMMAND_KEEPALIVE;
        return true;
    case JETKVM_HIDRPC_EVENT_KEYBOARD_MACRO_REPORT:
    case JETKVM_HIDRPC_EVENT_CANCEL_KEYBOARD_MACRO_REPORT:
    case JETKVM_HIDRPC_EVENT_TYPE_TEXT:
        return false;
    }
    return false;
}

static bool copy_macro_event(const jetkvm_hidrpc_event_t *event,
                             macro_command_t *macro)
{
    if (event->type != JETKVM_HIDRPC_EVENT_KEYBOARD_MACRO_REPORT ||
        event->data.macro.step_count > JETKVM_HIDRPC_MACRO_MAX_STEPS) {
        return false;
    }
    memset(macro, 0, sizeof(*macro));
    macro->run = event->data.macro.run;
    macro->step_count = event->data.macro.step_count;
    for (uint32_t i = 0; i < macro->step_count; ++i) {
        if (!jetkvm_hidrpc_macro_step_at(&event->data.macro, i,
                                         &macro->steps[i])) {
            return false;
        }
    }
    return true;
}

/* Call with macro_mutex held. A run that waited in the mailbox and is
 * replaced there ends without having started. */
static BaseType_t post_macro(QueueHandle_t queue, const macro_command_t *macro,
                             bool *replaced_pending)
{
    *replaced_pending = uxQueueMessagesWaiting(queue) != 0U;
    BaseType_t queued = xQueueOverwrite(queue, macro);
    if (queued != pdPASS) {
        return queued;
    }
    uint8_t *released = NULL;
    portENTER_CRITICAL(&s_state_lock);
    if (*replaced_pending) {
        push_macro_event_locked(false, s_ctx.mailbox_run);
        end_token_macro_locked(s_ctx.mailbox_sequence, false);
        if (s_ctx.mailbox_paste != 0U) {
            released = release_paste_locked(s_ctx.mailbox_paste);
        }
    }
    s_ctx.mailbox_run = macro->run;
    s_ctx.mailbox_sequence = macro->action_sequence;
    s_ctx.mailbox_paste = macro->paste ? macro->action_sequence : 0U;
    portEXIT_CRITICAL(&s_state_lock);
    paste_free(released);
    return queued;
}

static jetkvm_hid_input_submit_result_t submit_macro_event(
    uint32_t generation, const jetkvm_hidrpc_event_t *event)
{
    macro_command_t macro;
    if (!copy_macro_event(event, &macro)) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.submitted++;
        s_ctx.stats.macro_rejected++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_INVALID_ARGUMENT;
    }

    QueueHandle_t queue;
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.submitted++;
    if (!s_ctx.initialized || s_ctx.stopping || !s_ctx.accepting_input) {
        s_ctx.stats.macro_rejected++;
        if (s_ctx.initialized && generation == s_ctx.active_generation) {
            push_macro_event_locked(false, macro.run);
        }
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_NOT_READY;
    }
    if (generation != s_ctx.active_generation) {
        s_ctx.stats.stale_generation_dropped++;
        s_ctx.stats.macro_rejected++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_STALE_GENERATION;
    }
    macro.generation = generation;
    macro.epoch = s_ctx.active_epoch;
    macro.action_sequence = next_macro_action_sequence_locked();
    queue = s_ctx.macro_queue;
    portEXIT_CRITICAL(&s_state_lock);

    /* Zero-tick acquisition preserves the WebRTC callback boundary while
     * making pending replacement accounting atomic with worker receive. */
    if (xSemaphoreTake(s_ctx.macro_mutex, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.macro_rejected++;
        push_macro_event_locked(false, macro.run);
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE;
    }
    bool replaced_pending = false;
    BaseType_t queued = post_macro(queue, &macro, &replaced_pending);
    xSemaphoreGive(s_ctx.macro_mutex);
    if (queued != pdPASS) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.macro_rejected++;
        push_macro_event_locked(false, macro.run);
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL;
    }

    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.enqueued++;
    s_ctx.stats.macro_accepted++;
    if (replaced_pending) {
        s_ctx.stats.macro_cancelled++;
        s_ctx.stats.macro_replaced++;
    }
    portEXIT_CRITICAL(&s_state_lock);
    notify_worker();
    return JETKVM_HID_INPUT_SUBMIT_ACCEPTED;
}

static jetkvm_hid_input_submit_result_t submit_macro_cancel(
    uint32_t generation)
{
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.submitted++;
    if (!s_ctx.initialized || s_ctx.stopping || !s_ctx.accepting_input) {
        s_ctx.stats.macro_rejected++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_NOT_READY;
    }
    if (generation != s_ctx.active_generation) {
        s_ctx.stats.stale_generation_dropped++;
        s_ctx.stats.macro_rejected++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_STALE_GENERATION;
    }
    s_ctx.macro_cancel_sequence = next_macro_action_sequence_locked();
    s_ctx.type_cancel_sequence = s_ctx.macro_cancel_sequence;
    s_ctx.stats.enqueued++;
    s_ctx.stats.macro_cancel_requests++;
    portEXIT_CRITICAL(&s_state_lock);
    notify_worker();
    return JETKVM_HID_INPUT_SUBMIT_ACCEPTED;
}

static jetkvm_hid_input_submit_result_t check_submitter_locked(
    uint32_t generation)
{
    s_ctx.stats.submitted++;
    if (!s_ctx.initialized || s_ctx.stopping || !s_ctx.accepting_input) {
        return JETKVM_HID_INPUT_SUBMIT_NOT_READY;
    }
    if (generation != s_ctx.active_generation) {
        s_ctx.stats.stale_generation_dropped++;
        return JETKVM_HID_INPUT_SUBMIT_STALE_GENERATION;
    }
    return JETKVM_HID_INPUT_SUBMIT_ACCEPTED;
}

static jetkvm_hid_input_submit_result_t submit_type_text(
    uint32_t generation, int64_t received_at_us,
    const jetkvm_hidrpc_type_text_t *text)
{
    const uint32_t capacity = JETKVM_HID_INPUT_TYPE_TEXT_RING_BYTES;
    input_command_t command = {
        .type = COMMAND_TYPE_TEXT,
        .generation = generation,
        .received_at_us = received_at_us,
        .data.type_text = {
            .size = (uint16_t)text->text_size,
            .delay_ms = text->delay_ms,
        },
    };
    portENTER_CRITICAL(&s_state_lock);
    jetkvm_hid_input_submit_result_t result =
        check_submitter_locked(generation);
    if (result == JETKVM_HID_INPUT_SUBMIT_ACCEPTED) {
        if (s_ctx.type_ring_epoch != s_ctx.active_epoch) {
            s_ctx.type_ring_epoch = s_ctx.active_epoch;
            s_ctx.type_ring_head = 0U;
            s_ctx.type_ring_tail = 0U;
            s_ctx.type_ring_retired = 0U;
        }
        if (text->text_size >
            capacity - (s_ctx.type_ring_head - s_ctx.type_ring_tail)) {
            s_ctx.stats.type_text_dropped++;
            result = JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL;
        } else {
            command.epoch = s_ctx.active_epoch;
            command.data.type_text.sequence =
                next_macro_action_sequence_locked();
            command.data.type_text.offset = s_ctx.type_ring_head;
            s_ctx.type_ring_head += (uint32_t)text->text_size;
        }
    }
    QueueHandle_t queue = s_ctx.queue;
    portEXIT_CRITICAL(&s_state_lock);
    if (result != JETKVM_HID_INPUT_SUBMIT_ACCEPTED) {
        return result;
    }

    for (size_t i = 0U; i < text->text_size; ++i) {
        s_type_ring[(command.data.type_text.offset + i) & (capacity - 1U)] =
            text->text[i];
    }
    if (xQueueSendToBack(queue, &command, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.queue_full_dropped++;
        if (s_ctx.type_ring_epoch == command.epoch &&
            s_ctx.type_ring_head ==
                command.data.type_text.offset + text->text_size) {
            s_ctx.type_ring_head = command.data.type_text.offset;
        }
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL;
    }
    UBaseType_t depth = uxQueueMessagesWaiting(queue);
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.enqueued++;
    if (depth > s_ctx.stats.queue_high_watermark) {
        s_ctx.stats.queue_high_watermark = depth;
    }
    portEXIT_CRITICAL(&s_state_lock);
    notify_worker();
    return JETKVM_HID_INPUT_SUBMIT_ACCEPTED;
}

/* Runs on the one transport thread that submits HID RPC, so a paste has one
 * writer. */
static jetkvm_hid_input_submit_result_t submit_paste_piece(
    uint32_t generation, const jetkvm_hidrpc_type_text_t *piece)
{
    uint8_t *fresh = NULL;
    bool posting = false;
    if (piece->first) {
        portENTER_CRITICAL(&s_state_lock);
        SemaphoreHandle_t mutex = s_ctx.macro_mutex;
        portEXIT_CRITICAL(&s_state_lock);
        posting = mutex != NULL &&
                  xSemaphoreTake(mutex, pdMS_TO_TICKS(PASTE_POST_WAIT_MS)) ==
                      pdTRUE;
    }
    uint8_t *released = NULL;
    uint8_t *unused = NULL;
    uint8_t *target = NULL;
    portENTER_CRITICAL(&s_state_lock);
    paste_state_t *paste = &s_ctx.paste;
    if (piece->first && posting && paste->buffer == NULL) {
        portEXIT_CRITICAL(&s_state_lock);
        fresh = paste_alloc(JETKVM_HID_INPUT_PASTE_MAX_BYTES);
        portENTER_CRITICAL(&s_state_lock);
    }
    jetkvm_hid_input_submit_result_t result =
        check_submitter_locked(generation);
    if (result != JETKVM_HID_INPUT_SUBMIT_ACCEPTED) {
        unused = fresh;
        if (piece->first && s_ctx.initialized &&
            generation == s_ctx.active_generation &&
            result == JETKVM_HID_INPUT_SUBMIT_NOT_READY) {
            push_macro_event_locked(false, piece->run);
        }
    } else if (piece->first && !posting) {
        s_ctx.stats.macro_rejected++;
        push_macro_event_locked(false, piece->run);
        unused = fresh;
        result = JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE;
    } else if (piece->first) {
        uint8_t *buffer = paste->buffer;
        const bool replacing = buffer != NULL;
        if (buffer == NULL) {
            buffer = fresh;
        } else {
            unused = fresh;
        }
        memset(paste, 0, sizeof(*paste));
        if (replacing) {
            s_ctx.macro_cancel_sequence = next_macro_action_sequence_locked();
        }
        paste->sequence = next_macro_action_sequence_locked();
        paste->run = piece->run;
        const bool refused =
            buffer == NULL ||
            piece->text_size > JETKVM_HID_INPUT_PASTE_MAX_BYTES;
        if (refused) {
            push_macro_event_locked(false, piece->run);
            paste->last = true;
            released = buffer;
            result = JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL;
        } else {
            paste->buffer = buffer;
            s_paste_macro = (macro_command_t){
                .generation = generation,
                .epoch = s_ctx.active_epoch,
                .action_sequence = paste->sequence,
                .paste = true,
                .after_text =
                    s_ctx.type_ring_epoch == s_ctx.active_epoch &&
                    s_ctx.type_ring_tail != s_ctx.type_ring_head,
                .run = piece->run,
                .delay_ms = piece->delay_ms,
                .text_epoch = s_ctx.type_ring_epoch,
                .text_head = s_ctx.type_ring_head,
            };
        }
    } else if (paste->buffer == NULL || paste->run != piece->run ||
               paste->last ||
               paste->sequence <= s_ctx.macro_cancel_sequence) {
        result = JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED;
    }
    if (result == JETKVM_HID_INPUT_SUBMIT_ACCEPTED &&
        piece->text_size > JETKVM_HID_INPUT_PASTE_MAX_BYTES - paste->size) {
        s_ctx.macro_cancel_sequence = next_macro_action_sequence_locked();
        s_ctx.stats.paste_overflows++;
        paste->last = true;
        result = JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL;
    }
    if (result == JETKVM_HID_INPUT_SUBMIT_ACCEPTED) {
        paste->writing = true;
        target = paste->buffer + paste->size;
    }
    portEXIT_CRITICAL(&s_state_lock);
    paste_free(released);
    paste_free(unused);
    released = NULL;
    unused = NULL;

    if (target != NULL) {
        memcpy(target, piece->text, piece->text_size);
        portENTER_CRITICAL(&s_state_lock);
        paste->writing = false;
        paste->size += (uint32_t)piece->text_size;
        paste->last = paste->last || piece->last;
        if (paste->release) {
            released = paste->buffer;
            memset(paste, 0, sizeof(*paste));
        }
        portEXIT_CRITICAL(&s_state_lock);
        paste_free(released);
        released = NULL;
    }

    if (result == JETKVM_HID_INPUT_SUBMIT_ACCEPTED && piece->first) {
        bool replaced_pending = false;
        BaseType_t queued = post_macro(s_ctx.macro_queue, &s_paste_macro,
                                       &replaced_pending);
        xSemaphoreGive(s_ctx.macro_mutex);
        posting = false;
        portENTER_CRITICAL(&s_state_lock);
        if (queued == pdPASS) {
            s_ctx.stats.enqueued++;
            s_ctx.stats.macro_accepted++;
            if (replaced_pending) {
                s_ctx.stats.macro_cancelled++;
                s_ctx.stats.macro_replaced++;
            }
        } else {
            s_ctx.stats.macro_rejected++;
            s_ctx.macro_cancel_sequence = s_paste_macro.action_sequence;
            push_macro_event_locked(false, piece->run);
            released = release_paste_locked(s_paste_macro.action_sequence);
            result = JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE;
        }
        portEXIT_CRITICAL(&s_state_lock);
        paste_free(released);
        released = NULL;
    }
    if (posting) {
        xSemaphoreGive(s_ctx.macro_mutex);
    }
    if (result != JETKVM_HID_INPUT_SUBMIT_NOT_READY &&
        result != JETKVM_HID_INPUT_SUBMIT_STALE_GENERATION) {
        notify_worker();
    }
    return result;
}

static jetkvm_hid_input_submit_result_t submit_event(
    uint32_t generation, const jetkvm_hidrpc_event_t *event, bool movement_only)
{
    /* Capture before validation, locks or queue inspection. Worker scheduling
     * must never change the semantic arrival time of a keepalive. */
    const int64_t received_at_us = esp_timer_get_time();
    if (event == NULL || generation == 0U) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.invalid_events++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_INVALID_ARGUMENT;
    }

    if (movement_only && event->type != JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT &&
        event->type != JETKVM_HIDRPC_EVENT_REL_MOUSE_REPORT) {
        return JETKVM_HID_INPUT_SUBMIT_NOT_SUPPORTED;
    }
    if (event->type == JETKVM_HIDRPC_EVENT_KEYBOARD_MACRO_REPORT) {
        return submit_macro_event(generation, event);
    }
    if (event->type == JETKVM_HIDRPC_EVENT_CANCEL_KEYBOARD_MACRO_REPORT) {
        return submit_macro_cancel(generation);
    }
    if (event->type == JETKVM_HIDRPC_EVENT_TYPE_TEXT) {
        return event->data.type_text.paste ?
            submit_paste_piece(generation, &event->data.type_text) :
            submit_type_text(generation, received_at_us,
                             &event->data.type_text);
    }

    input_command_t command = {
        .generation = generation,
        .received_at_us = received_at_us,
    };
    if (!copy_event_to_command(event, &command)) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.invalid_events++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_INVALID_ARGUMENT;
    }

    bool pure_absolute_move = false;
    bool mouse_state_change = false;
    QueueHandle_t queue;
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.submitted++;
    if (!s_ctx.initialized || s_ctx.stopping || !s_ctx.accepting_input) {
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_NOT_READY;
    }
    if (generation != s_ctx.active_generation) {
        s_ctx.stats.stale_generation_dropped++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_STALE_GENERATION;
    }
    command.epoch = s_ctx.active_epoch;
    /* Partially reliable movement can arrive after a reliable button release.
     * Only the reliable channel owns button transitions, within this epoch. */
    if (movement_only) {
        if (command.type == COMMAND_ABSOLUTE_MOUSE)
            command.data.absolute_mouse.buttons = s_ctx.submitted_absolute_buttons;
        else
            command.data.relative_mouse.buttons = s_ctx.submitted_relative_buttons;
    }
    bool cancels_macro = command.type == COMMAND_KEYBOARD ||
                         command.type == COMMAND_KEYPRESS;
    if (cancels_macro) {
        command.order = next_macro_action_sequence_locked();
        if (s_ctx.paste.buffer == NULL ||
            s_ctx.paste.sequence <= s_ctx.macro_cancel_sequence) {
            s_ctx.macro_cancel_sequence = command.order;
        }
    }
    if (command.type == COMMAND_ABSOLUTE_MOUSE) {
        pure_absolute_move = command.data.absolute_mouse.buttons ==
                             s_ctx.submitted_absolute_buttons;
    }
    mouse_state_change = !movement_only &&
        ((command.type == COMMAND_ABSOLUTE_MOUSE && !pure_absolute_move) ||
         (command.type == COMMAND_RELATIVE_MOUSE &&
          command.data.relative_mouse.buttons != s_ctx.submitted_relative_buttons));
    queue = s_ctx.queue;
    portEXIT_CRITICAL(&s_state_lock);

    UBaseType_t depth = uxQueueMessagesWaiting(queue);
    if (pure_absolute_move &&
        depth >= JETKVM_HID_INPUT_QUEUE_LENGTH -
                     JETKVM_HID_INPUT_RESERVED_STATE_SLOTS) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.absolute_move_dropped++;
        s_ctx.stats.absolute_move_backpressure_dropped++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE;
    }

    /* The peer/data-channel thread must never wait behind USB work. */
    BaseType_t queued = command.type == COMMAND_KEEPALIVE
                            ? xQueueSendToFront(queue, &command, 0)
                            : xQueueSendToBack(queue, &command, 0);
    if (queued != pdTRUE) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.queue_full_dropped++;
        if (mouse_state_change && generation == s_ctx.active_generation &&
            command.epoch == s_ctx.active_epoch) {
            /* A reliable release must not leave the cached button pressed.
             * Invalidate queued input and request an out-of-band release; this
             * remains nonblocking even when every queue slot is occupied. */
            s_ctx.active_epoch++;
            s_ctx.submitted_absolute_buttons = 0;
            s_ctx.submitted_relative_buttons = 0;
            s_ctx.overflow_release = true;
            s_ctx.stats.release_requests++;
        }
        if (pure_absolute_move) {
            s_ctx.stats.absolute_move_dropped++;
        }
        portEXIT_CRITICAL(&s_state_lock);
        if (cancels_macro || mouse_state_change) {
            notify_worker();
        }
        return JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL;
    }

    depth = uxQueueMessagesWaiting(queue);
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.enqueued++;
    if (command.type == COMMAND_ABSOLUTE_MOUSE &&
        s_ctx.initialized && !s_ctx.stopping && s_ctx.accepting_input &&
        command.generation == s_ctx.active_generation &&
        command.epoch == s_ctx.active_epoch) {
        s_ctx.submitted_absolute_buttons =
            command.data.absolute_mouse.buttons;
    }
    if (command.type == COMMAND_RELATIVE_MOUSE &&
        s_ctx.initialized && !s_ctx.stopping && s_ctx.accepting_input &&
        command.generation == s_ctx.active_generation &&
        command.epoch == s_ctx.active_epoch) {
        s_ctx.submitted_relative_buttons = command.data.relative_mouse.buttons;
    }
    if (depth > s_ctx.stats.queue_high_watermark) {
        s_ctx.stats.queue_high_watermark = depth;
    }
    portEXIT_CRITICAL(&s_state_lock);
    notify_worker();
    return JETKVM_HID_INPUT_SUBMIT_ACCEPTED;
}

jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_event(
    uint32_t generation, const jetkvm_hidrpc_event_t *event)
{
    return submit_event(generation, event, false);
}

jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_movement(
    uint32_t generation, const jetkvm_hidrpc_event_t *event)
{
    return submit_event(generation, event, true);
}

esp_err_t jetkvm_hid_input_submit_local_mouse_move(int8_t dx, int8_t dy)
{
    input_command_t command = {
        .type = COMMAND_MOUSE_MOVE,
        .local = true,
        .received_at_us = esp_timer_get_time(),
        .data.mouse_move = {
            .dx = dx,
            .dy = dy,
        },
    };
    QueueHandle_t queue = NULL;
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.submitted++;
    if (!s_ctx.initialized || s_ctx.stopping || !s_ctx.usb_available ||
        s_ctx.worker_paused) {
        portEXIT_CRITICAL(&s_state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    command.epoch = s_ctx.active_epoch;
    queue = s_ctx.queue;
    portEXIT_CRITICAL(&s_state_lock);

    if (xQueueSendToBack(queue, &command, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.queue_full_dropped++;
        portEXIT_CRITICAL(&s_state_lock);
        return ESP_ERR_TIMEOUT;
    }
    UBaseType_t depth = uxQueueMessagesWaiting(queue);
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.enqueued++;
    if (depth > s_ctx.stats.queue_high_watermark) {
        s_ctx.stats.queue_high_watermark = depth;
    }
    portEXIT_CRITICAL(&s_state_lock);
    notify_worker();
    return ESP_OK;
}

jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_local_event(
    const jetkvm_hidrpc_event_t *event)
{
    input_command_t command = {
        .local = true,
        .received_at_us = esp_timer_get_time(),
    };
    if (event == NULL || event->type == JETKVM_HIDRPC_EVENT_KEYPRESS_KEEPALIVE_REPORT ||
        !copy_event_to_command(event, &command)) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.invalid_events++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_INVALID_ARGUMENT;
    }
    const bool cancels_macro = command.type == COMMAND_KEYBOARD ||
                               command.type == COMMAND_KEYPRESS;
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.submitted++;
    if (!s_ctx.initialized || s_ctx.stopping || !s_ctx.usb_available ||
        s_ctx.worker_paused) {
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_NOT_READY;
    }
    command.epoch = s_ctx.active_epoch;
    if (cancels_macro) {
        s_ctx.macro_cancel_sequence = next_macro_action_sequence_locked();
    }
    QueueHandle_t queue = s_ctx.queue;
    portEXIT_CRITICAL(&s_state_lock);

    static const jetkvm_hidrpc_keyboard_report_t no_keys = {0};
    const bool mouse = command.type == COMMAND_ABSOLUTE_MOUSE ||
                       command.type == COMMAND_RELATIVE_MOUSE;
    const bool keyboard = command.type == COMMAND_KEYBOARD;
    const bool all_up =
        (command.type == COMMAND_ABSOLUTE_MOUSE &&
         command.data.absolute_mouse.buttons == 0U) ||
        (command.type == COMMAND_RELATIVE_MOUSE &&
         command.data.relative_mouse.buttons == 0U) ||
        (keyboard &&
         memcmp(&command.data.keyboard, &no_keys, sizeof(no_keys)) == 0);
    if (xQueueSendToBack(queue, &command, 0) != pdTRUE) {
        /* The host keeps a button or key of the token down when its release
         * finds the queue full: release all, as the browser path does. */
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.queue_full_dropped++;
        const bool release =
            all_up && command.epoch == s_ctx.active_epoch &&
            (mouse ? s_ctx.local_mouse_held : s_ctx.local_keys_held);
        if (release) {
            s_ctx.active_epoch++;
            s_ctx.submitted_absolute_buttons = 0;
            s_ctx.submitted_relative_buttons = 0;
            s_ctx.local_mouse_held = false;
            s_ctx.local_keys_held = false;
            s_ctx.overflow_release = true;
            s_ctx.stats.release_requests++;
        }
        portEXIT_CRITICAL(&s_state_lock);
        if (release) {
            notify_worker();
        }
        return JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL;
    }
    UBaseType_t depth = uxQueueMessagesWaiting(queue);
    portENTER_CRITICAL(&s_state_lock);
    if (mouse) {
        s_ctx.local_mouse_held = !all_up;
    } else if (keyboard) {
        s_ctx.local_keys_held = !all_up;
    }
    s_ctx.stats.enqueued++;
    if (depth > s_ctx.stats.queue_high_watermark) {
        s_ctx.stats.queue_high_watermark = depth;
    }
    portEXIT_CRITICAL(&s_state_lock);
    notify_worker();
    return JETKVM_HID_INPUT_SUBMIT_ACCEPTED;
}

bool jetkvm_hid_input_macro_busy(void)
{
    portENTER_CRITICAL(&s_state_lock);
    bool ready = s_ctx.initialized && !s_ctx.stopping &&
                 s_ctx.macro_mutex != NULL;
    QueueHandle_t queue = s_ctx.macro_queue;
    portEXIT_CRITICAL(&s_state_lock);
    if (!ready) {
        return false;
    }
    /* The worker moves a macro from the mailbox to "starting" under this
     * mutex, so the macro is in one of the two places here. */
    xSemaphoreTake(s_ctx.macro_mutex, portMAX_DELAY);
    bool busy = uxQueueMessagesWaiting(queue) != 0U;
    portENTER_CRITICAL(&s_state_lock);
    busy = busy || s_ctx.macro_active || s_ctx.macro_starting;
    portEXIT_CRITICAL(&s_state_lock);
    xSemaphoreGive(s_ctx.macro_mutex);
    return busy;
}

jetkvm_hid_input_token_macro_state_t jetkvm_hid_input_token_macro_state(
    uint32_t run)
{
    portENTER_CRITICAL(&s_state_lock);
    jetkvm_hid_input_token_macro_state_t state =
        run != 0U && s_ctx.token_run == run ?
            s_ctx.token_state : JETKVM_HID_INPUT_TOKEN_MACRO_STOPPED;
    portEXIT_CRITICAL(&s_state_lock);
    return state;
}

void jetkvm_hid_input_cancel_token_macro(uint32_t run)
{
    portENTER_CRITICAL(&s_state_lock);
    bool cancel = run != 0U && s_ctx.initialized && !s_ctx.stopping &&
                  s_ctx.token_run == run &&
                  s_ctx.token_state == JETKVM_HID_INPUT_TOKEN_MACRO_RUNNING;
    if (cancel) {
        s_ctx.token_stop = true;
        s_ctx.stats.macro_cancel_requests++;
    }
    portEXIT_CRITICAL(&s_state_lock);
    if (cancel) {
        notify_worker();
    }
}

static jetkvm_hid_input_submit_result_t submit_local_macro(
    const jetkvm_hidrpc_macro_step_t *steps, uint32_t step_count,
    bool replace, uint32_t *run)
{
    if (steps == NULL || step_count == 0U ||
        step_count > JETKVM_HIDRPC_MACRO_MAX_STEPS) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.submitted++;
        s_ctx.stats.macro_rejected++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_INVALID_ARGUMENT;
    }
    macro_command_t macro;
    memset(&macro, 0, sizeof(macro));
    macro.local = true;
    macro.step_count = step_count;
    memcpy(macro.steps, steps, (size_t)step_count * sizeof(steps[0]));

    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.submitted++;
    bool ready = s_ctx.initialized && !s_ctx.stopping &&
                 s_ctx.usb_available && !s_ctx.worker_paused &&
                 s_ctx.macro_mutex != NULL;
    QueueHandle_t queue = s_ctx.macro_queue;
    portEXIT_CRITICAL(&s_state_lock);
    if (!ready) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.macro_rejected++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_NOT_READY;
    }

    /* The worker takes a macro from the mailbox and marks it as starting
     * under this mutex, so the busy check below cannot miss a macro. */
    if (xSemaphoreTake(s_ctx.macro_mutex, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.macro_rejected++;
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE;
    }
    bool replaced_pending = uxQueueMessagesWaiting(queue) != 0U;
    portENTER_CRITICAL(&s_state_lock);
    bool busy = replaced_pending || s_ctx.macro_active ||
                s_ctx.macro_starting;
    if (!replace && busy) {
        s_ctx.stats.macro_rejected++;
        portEXIT_CRITICAL(&s_state_lock);
        xSemaphoreGive(s_ctx.macro_mutex);
        return JETKVM_HID_INPUT_SUBMIT_BUSY;
    }
    macro.epoch = s_ctx.active_epoch;
    macro.action_sequence = next_macro_action_sequence_locked();
    if (run != NULL) {
        *run = macro.action_sequence;
        s_ctx.token_run = macro.action_sequence;
        s_ctx.token_state = JETKVM_HID_INPUT_TOKEN_MACRO_RUNNING;
        s_ctx.token_stop = false;
    }
    portEXIT_CRITICAL(&s_state_lock);
    BaseType_t queued = post_macro(queue, &macro, &replaced_pending);
    xSemaphoreGive(s_ctx.macro_mutex);
    if (queued != pdPASS) {
        portENTER_CRITICAL(&s_state_lock);
        s_ctx.stats.macro_rejected++;
        end_token_macro_locked(macro.action_sequence, false);
        portEXIT_CRITICAL(&s_state_lock);
        return JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL;
    }

    portENTER_CRITICAL(&s_state_lock);
    s_ctx.stats.enqueued++;
    s_ctx.stats.macro_accepted++;
    if (replaced_pending) {
        s_ctx.stats.macro_cancelled++;
        s_ctx.stats.macro_replaced++;
    }
    portEXIT_CRITICAL(&s_state_lock);
    notify_worker();
    return JETKVM_HID_INPUT_SUBMIT_ACCEPTED;
}

jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_local_macro(
    const jetkvm_hidrpc_macro_step_t *steps, uint32_t step_count,
    bool replace)
{
    return submit_local_macro(steps, step_count, replace, NULL);
}

jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_token_macro(
    const jetkvm_hidrpc_macro_step_t *steps, uint32_t step_count,
    uint32_t *run)
{
    if (run == NULL) {
        return JETKVM_HID_INPUT_SUBMIT_INVALID_ARGUMENT;
    }
    *run = 0U;
    return submit_local_macro(steps, step_count, false, run);
}

size_t jetkvm_hid_input_read_macro_events(
    uint32_t *sequence, jetkvm_hid_input_macro_event_t *events,
    size_t capacity)
{
    if (sequence == NULL || (events == NULL && capacity != 0U)) {
        return 0U;
    }
    size_t count = 0U;
    portENTER_CRITICAL(&s_state_lock);
    uint32_t newest = s_ctx.macro_event_sequence;
    uint32_t next = *sequence;
    if (newest - next > JETKVM_HID_INPUT_MACRO_EVENT_COUNT) {
        next = newest - JETKVM_HID_INPUT_MACRO_EVENT_COUNT;
    }
    while (next != newest && count < capacity) {
        events[count++] = s_ctx.macro_events[next & MACRO_EVENT_MASK];
        next++;
    }
    *sequence = next;
    portEXIT_CRITICAL(&s_state_lock);
    return count;
}

void jetkvm_hid_input_set_keyboard_layout(
    const jetkvm_keyboard_layout_t *layout)
{
    portENTER_CRITICAL(&s_state_lock);
    s_ctx.layout = layout;
    portEXIT_CRITICAL(&s_state_lock);
}

int64_t jetkvm_hid_input_last_user_input_us(void)
{
    int64_t last_user_input_us;
    portENTER_CRITICAL(&s_state_lock);
    last_user_input_us = s_ctx.last_user_input_us;
    portEXIT_CRITICAL(&s_state_lock);
    return last_user_input_us;
}

esp_err_t jetkvm_hid_input_get_snapshot(
    jetkvm_hid_input_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(snapshot, 0, sizeof(*snapshot));
    portENTER_CRITICAL(&s_state_lock);
    snapshot->initialized = s_ctx.initialized;
    snapshot->usb_available = s_ctx.usb_available;
    snapshot->accepting_input = s_ctx.accepting_input;
    snapshot->active_generation = s_ctx.active_generation;
    snapshot->keyboard_leds = s_ctx.keyboard_leds;
    snapshot->macro_active = s_ctx.macro_active;
    snapshot->macro_run = s_ctx.macro_run;
    snapshot->macro_event_sequence = s_ctx.macro_event_sequence;
    snapshot->macro_step_index = s_ctx.macro_step_index;
    snapshot->macro_step_count = s_ctx.macro_step_count;
    snapshot->macro_state_revision = s_ctx.macro_state_revision;
    snapshot->keyboard_revision = s_ctx.keyboard_revision;
    snapshot->last_user_input_us = s_ctx.last_user_input_us;
    portEXIT_CRITICAL(&s_state_lock);

    esp_err_t error = jetkvm_usb_hid_get_state(&snapshot->usb);
    if (error != ESP_OK) {
        return error;
    }
    if (snapshot->usb_available) {
        snapshot->keyboard_leds = snapshot->usb.keyboard_leds;
    }
    return jetkvm_usb_hid_get_keyboard_state(&snapshot->keyboard);
}

esp_err_t jetkvm_hid_input_get_stats(jetkvm_hid_input_stats_t *stats)
{
    if (stats == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_state_lock);
    *stats = s_ctx.stats;
    portEXIT_CRITICAL(&s_state_lock);
    return ESP_OK;
}

bool jetkvm_hid_input_get_keyboard_led_state(
    jetkvm_keyboard_led_state_t *state, void *ctx)
{
    (void)ctx;
    if (state == NULL) {
        return false;
    }
    jetkvm_hid_input_snapshot_t snapshot;
    if (jetkvm_hid_input_get_snapshot(&snapshot) != ESP_OK ||
        !snapshot.initialized) {
        return false;
    }
    *state = (jetkvm_keyboard_led_state_t) {
        .num_lock = (snapshot.keyboard_leds & 0x01U) != 0U,
        .caps_lock = (snapshot.keyboard_leds & 0x02U) != 0U,
        .scroll_lock = (snapshot.keyboard_leds & 0x04U) != 0U,
        .compose = (snapshot.keyboard_leds & 0x08U) != 0U,
        .kana = (snapshot.keyboard_leds & 0x10U) != 0U,
        .shift = (snapshot.keyboard.modifier & (0x02U | 0x20U)) != 0U,
    };
    return true;
}

bool jetkvm_hid_input_get_key_down_state(
    jetkvm_hidrpc_keyboard_report_t *state, void *ctx)
{
    (void)ctx;
    if (state == NULL) {
        return false;
    }
    jetkvm_hid_input_snapshot_t snapshot;
    if (jetkvm_hid_input_get_snapshot(&snapshot) != ESP_OK ||
        !snapshot.initialized) {
        return false;
    }
    state->modifier = snapshot.keyboard.modifier;
    memcpy(state->keys, snapshot.keyboard.keycodes, sizeof(state->keys));
    return true;
}

bool jetkvm_hid_input_get_usb_state(jetkvm_usb_state_t *state, void *ctx)
{
    (void)ctx;
    if (state == NULL) {
        return false;
    }
    jetkvm_hid_input_snapshot_t snapshot;
    if (jetkvm_hid_input_get_snapshot(&snapshot) != ESP_OK) {
        return false;
    }
    if (!snapshot.usb.initialized || !snapshot.usb.connected) {
        *state = JETKVM_USB_STATE_NOT_ATTACHED;
    } else if (snapshot.usb.suspended) {
        *state = JETKVM_USB_STATE_SUSPENDED;
    } else if (snapshot.usb.mounted) {
        *state = JETKVM_USB_STATE_CONFIGURED;
    } else {
        /* tud_connected() becomes true on the first setup packet. TinyUSB
         * keeps its SET_ADDRESS bit private, so claiming ADDRESSED here would
         * overstate what the public API proves. ATTACHED is the conservative
         * lower-bound state until configuration completes. */
        *state = JETKVM_USB_STATE_ATTACHED;
    }
    return true;
}

bool jetkvm_hid_input_get_usb_configuration(
    jetkvm_usb_configuration_snapshot_t *snapshot, void *ctx)
{
    (void)ctx;
    if (snapshot == NULL) {
        return false;
    }

    jetkvm_usb_hid_configuration_snapshot_t usb = {0};
    if (jetkvm_usb_hid_get_configuration_snapshot(&usb) != ESP_OK) {
        return false;
    }
    *snapshot = (jetkvm_usb_configuration_snapshot_t) {
        .vendor_id = usb.vendor_id,
        .product_id = usb.product_id,
        .absolute_mouse = usb.absolute_mouse,
        .relative_mouse = usb.relative_mouse,
        .keyboard = usb.keyboard,
        .mass_storage = usb.mass_storage,
        .serial_console = usb.serial_console,
        .audio = usb.audio,
        .microphone = usb.microphone,
        .camera = usb.camera,
        .emulation_enabled = usb.emulation_enabled,
    };
    memcpy(snapshot->serial_number, usb.serial_number,
           sizeof(snapshot->serial_number));
    memcpy(snapshot->manufacturer, usb.manufacturer,
           sizeof(snapshot->manufacturer));
    memcpy(snapshot->product, usb.product, sizeof(snapshot->product));
    memcpy(snapshot->configuration, usb.configuration,
           sizeof(snapshot->configuration));
    return true;
}

static jetkvm_usb_wake_result_t signal_remote_wakeup(void)
{
    bool bridge_initialized;
    portENTER_CRITICAL(&s_state_lock);
    bridge_initialized = s_ctx.initialized;
    portEXIT_CRITICAL(&s_state_lock);

    jetkvm_usb_hid_state_t usb = {0};
    if (jetkvm_usb_hid_get_state(&usb) != ESP_OK || !usb.initialized) {
        /* Once the bridge has initialized, an absent core is the normal
         * result of setUsbEmulationState(false), not a missing capability.
         * Match Go JetKVM: waking a deliberately detached host is a no-op. */
        return bridge_initialized ? JETKVM_USB_WAKE_NOOP :
                                    JETKVM_USB_WAKE_UNAVAILABLE;
    }

    /* Match JetKVM's no-op semantics for an absent or already-active host.
     * Crucially, do not call the core in these states: wake_attempts then
     * measures real suspended-bus attempts only. */
    if (!usb.connected || !usb.mounted || !usb.suspended) {
        return JETKVM_USB_WAKE_NOOP;
    }
    if (!usb.remote_wakeup_enabled) {
        return JETKVM_USB_WAKE_NOT_ENABLED;
    }

    esp_err_t error = jetkvm_usb_hid_remote_wakeup();
    if (error == ESP_OK) {
        return JETKVM_USB_WAKE_SUCCEEDED;
    }
    if (error == ESP_ERR_TIMEOUT) {
        return JETKVM_USB_WAKE_BUSY;
    }
    if (error != ESP_ERR_INVALID_STATE) {
        return JETKVM_USB_WAKE_FAILED;
    }

    /* Resolve a legitimate resume/detach race as a no-op. If the bus is
     * still suspended, INVALID_STATE means host permission disappeared or
     * the driver rejected the request and must remain visible as an error. */
    jetkvm_usb_hid_state_t after = {0};
    if (jetkvm_usb_hid_get_state(&after) != ESP_OK || !after.initialized) {
        return JETKVM_USB_WAKE_UNAVAILABLE;
    }
    if (!after.connected || !after.mounted || !after.suspended) {
        return JETKVM_USB_WAKE_NOOP;
    }
    return after.remote_wakeup_enabled ? JETKVM_USB_WAKE_FAILED :
                                         JETKVM_USB_WAKE_NOT_ENABLED;
}

static bool usb_takes_reports(void)
{
    jetkvm_usb_hid_state_t usb = {0};
    return jetkvm_usb_hid_get_state(&usb) == ESP_OK && usb.initialized &&
           usb.connected && usb.mounted && !usb.suspended;
}

/* A host whose display sleeps can keep its USB bus active: a remote wake then
 * has nothing to wake, and only input turns the display on. A suspended host
 * resumes its bus only during its own system resume, and takes reports after
 * that: 1.6 to 2.4 s after the remote wake on an N100 under Linux. */
static void press_wake_key(bool resuming)
{
    for (uint32_t waited = 0U; !usb_takes_reports();
         waited += WAKE_RESUME_POLL_MS) {
        if (!resuming || waited >= WAKE_RESUME_WAIT_MS) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(WAKE_RESUME_POLL_MS));
    }

    input_command_t command = {
        .type = COMMAND_WAKE_KEY,
        .local = true,
        .received_at_us = esp_timer_get_time(),
    };
    portENTER_CRITICAL(&s_state_lock);
    if (!s_ctx.initialized || s_ctx.stopping || !s_ctx.usb_available ||
        s_ctx.worker_paused) {
        portEXIT_CRITICAL(&s_state_lock);
        return;
    }
    command.epoch = s_ctx.active_epoch;
    command.order = next_macro_action_sequence_locked();
    QueueHandle_t queue = s_ctx.queue;
    portEXIT_CRITICAL(&s_state_lock);
    if (xQueueSendToBack(queue, &command, 0) == pdTRUE) {
        notify_worker();
    }
}

jetkvm_usb_wake_result_t jetkvm_hid_input_wake_host(void *ctx)
{
    (void)ctx;
    const jetkvm_usb_wake_result_t result = signal_remote_wakeup();
    if (result == JETKVM_USB_WAKE_SUCCEEDED ||
        result == JETKVM_USB_WAKE_NOOP) {
        press_wake_key(result == JETKVM_USB_WAKE_SUCCEEDED);
    }
    return result;
}
