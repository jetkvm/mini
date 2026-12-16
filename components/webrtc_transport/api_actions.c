/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "api_server.h"

#include <stdio.h>
#include <string.h>

#include "jetkvm_api_actions.h"
#include "jetkvm_hid_input.h"
#include "jetkvm_keyboard_layout.h"
#include "jetkvm_memory_policy.h"

#define ACTION_TYPE_DELAY_MS 20U
#define ACTION_KEY_DELAY_MS 50U
#define ACTION_WAIT_SLICE_MS 50U
#define ACTION_RELEASE_ATTEMPTS 10

typedef struct {
    jetkvm_api_action_batch_t batch;
    jetkvm_api_point_t points[JETKVM_API_ACTIONS_MAX_STEPS];
    jetkvm_api_region_t regions[JETKVM_API_ACTIONS_MAX_STEPS];
    jetkvm_hidrpc_macro_step_t macro_steps[JETKVM_HIDRPC_MACRO_MAX_STEPS];
} action_exec_t;

typedef struct {
    const jetkvm_keyboard_layout_t *layout;
    jetkvm_keyboard_system_t system;
} typing_layout_ctx_t;

static void set_error(jetkvm_api_error_t *error, int status, int code,
                      const char *message)
{
    error->status = status;
    error->code = code;
    snprintf(error->message, sizeof(error->message), "%s", message);
}

static bool validate_type_text(const char *text, size_t size, void *ctx,
                               char *reason, size_t capacity)
{
    const typing_layout_ctx_t *typing = ctx;
    if (typing->layout == NULL) {
        snprintf(reason, capacity,
                 "the keyboard layout of the JetKVM is unavailable");
        return false;
    }
    bool after_cr = false;
    size_t offset = 0U;
    for (;;) {
        uint32_t character = 0U;
        const size_t read = jetkvm_keyboard_text_next(
            (const uint8_t *)text + offset, size - offset, true, &after_cr,
            &character);
        if (read == 0U) {
            return true;
        }
        offset += read;
        if (character == 0U) {
            continue;
        }
        jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX];
        if (jetkvm_keyboard_layout_strokes(typing->layout, character,
                                           strokes) == 0U) {
            snprintf(reason, capacity,
                     "the character U+%04X at byte %u is not on the keyboard "
                     "of the JetKVM (%s layout for %s)",
                     (unsigned)character, (unsigned)(offset - read),
                     jetkvm_keyboard_layout_id(typing->layout),
                     jetkvm_keyboard_system_name(typing->system));
            return false;
        }
    }
}

static bool submit_event(const jetkvm_hidrpc_event_t *event,
                         jetkvm_api_error_t *error)
{
    if (jetkvm_hid_input_submit_local_event(event) ==
        JETKVM_HID_INPUT_SUBMIT_ACCEPTED) {
        return true;
    }
    set_error(error, 200, -32603,
              "the JetKVM could not send the input: its USB connection to "
              "the computer is not ready");
    return false;
}

static bool submit_keyboard(uint8_t modifier, const uint8_t keys[6],
                            jetkvm_api_error_t *error)
{
    jetkvm_hidrpc_event_t event = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT,
        .data.keyboard.modifier = modifier,
    };
    if (keys != NULL) {
        memcpy(event.data.keyboard.keys, keys, sizeof(event.data.keyboard.keys));
    }
    return submit_event(&event, error);
}

static bool release_keyboard(int attempts)
{
    const jetkvm_hidrpc_event_t clear = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT,
    };
    for (int i = 0; i < attempts; ++i) {
        if (i > 0) {
            api_delay_ms(20U);
        }
        if (jetkvm_hid_input_submit_local_event(&clear) ==
            JETKVM_HID_INPUT_SUBMIT_ACCEPTED) {
            return true;
        }
    }
    return false;
}

static bool release_mouse(int x, int y, int attempts)
{
    const jetkvm_hidrpc_event_t release = {
        .type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT,
        .data.abs_mouse = { .x = x, .y = y },
    };
    for (int i = 0; i < attempts; ++i) {
        if (i > 0) {
            api_delay_ms(20U);
        }
        if (jetkvm_hid_input_submit_local_event(&release) ==
            JETKVM_HID_INPUT_SUBMIT_ACCEPTED) {
            return true;
        }
    }
    return false;
}

static bool submit_abs_mouse(int x, int y, uint8_t buttons,
                             jetkvm_api_error_t *error)
{
    const jetkvm_hidrpc_event_t event = {
        .type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT,
        .data.abs_mouse = { .x = x, .y = y, .buttons = buttons },
    };
    return submit_event(&event, error);
}

static bool run_macro_steps(const api_call_t *call,
                            const jetkvm_hidrpc_macro_step_t *steps,
                            size_t count, jetkvm_api_error_t *error)
{
    if (!api_input_allowed(call, error)) {
        return false;
    }
    uint32_t macro = 0U;
    switch (jetkvm_hid_input_submit_token_macro(steps, (uint32_t)count,
                                                &macro)) {
    case JETKVM_HID_INPUT_SUBMIT_ACCEPTED:
        break;
    case JETKVM_HID_INPUT_SUBMIT_BUSY:
    case JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE:
        set_error(error, 409, JETKVM_API_ERROR_PERSON_INPUT,
                  "The keyboard is in use by a paste or a macro. Wait a few "
                  "seconds and try again.");
        return false;
    default:
        set_error(error, 200, -32603,
                  "the JetKVM could not send the input: its USB connection to "
                  "the computer is not ready");
        return false;
    }
    uint32_t steps_ms = 0U;
    for (size_t i = 0U; i < count; ++i) {
        steps_ms += steps[i].delay_ms;
    }
    return api_wait_token_macro(call, macro, steps_ms, error);
}

static bool check_absolute_mouse(api_call_t *call, jetkvm_api_error_t *error)
{
    static const char req[] =
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"getUsbDevices\"}";
    const char *reply = NULL;
    size_t reply_size = 0U;
    if (!api_rpc_run(call, req, sizeof(req) - 1U, &reply, &reply_size)) {
        set_error(error, 200, -32603,
                  "the JetKVM could not read USB device settings");
        return false;
    }
    cJSON *parsed = cJSON_ParseWithLength(reply, reply_size);
    const cJSON *result = cJSON_GetObjectItemCaseSensitive(parsed, "result");
    const bool absolute = cJSON_IsTrue(
        cJSON_GetObjectItemCaseSensitive(result, "absolute_mouse"));
    cJSON_Delete(parsed);
    if (!absolute) {
        set_error(error, 200, -32603,
                  "the pointer needs the absolute mouse, and it is off. A "
                  "person can turn it on in the USB device settings of the "
                  "JetKVM");
        return false;
    }
    return true;
}

static bool probe_screen(jetkvm_api_screen_t *screen, jetkvm_api_error_t *error)
{
    const jetkvm_video_screenshot_request_t req = { .sizes_only = true };
    jetkvm_video_screenshot_t shot = { 0 };
    const char *reason = api_screenshot(&req, &shot);
    if (reason != NULL) {
        set_error(error, 200, -32603, reason);
        return false;
    }
    *screen = (jetkvm_api_screen_t) {
        .source_width = shot.source_width,
        .source_height = shot.source_height,
        .shown_width = shot.shown_width,
        .shown_height = shot.shown_height,
        .view_width = shot.width,
        .view_height = shot.height,
    };
    return true;
}

static bool validate_geometry(const jetkvm_api_screen_t *screen,
                              action_exec_t *exec, jetkvm_api_error_t *error)
{
    const jetkvm_api_action_batch_t *batch = &exec->batch;
    const int space_w = batch->image_width > 0 ? batch->image_width :
        (batch->coord_space == JETKVM_API_COORD_FULL ? screen->source_width :
                                                       screen->view_width);
    const int space_h = batch->image_height > 0 ? batch->image_height :
        (batch->coord_space == JETKVM_API_COORD_FULL ? screen->source_height :
                                                       screen->view_height);
    for (size_t i = 0U; i < batch->count; ++i) {
        const jetkvm_api_action_step_t *step = &batch->steps[i];
        if (step->type == JETKVM_API_ACTION_CLICK ||
            step->type == JETKVM_API_ACTION_MOVE_MOUSE ||
            step->type == JETKVM_API_ACTION_SCROLL) {
            const int x = step->type == JETKVM_API_ACTION_CLICK ?
                step->data.click.x :
                (step->type == JETKVM_API_ACTION_MOVE_MOUSE ?
                     step->data.move_mouse.x : step->data.scroll.x);
            const int y = step->type == JETKVM_API_ACTION_CLICK ?
                step->data.click.y :
                (step->type == JETKVM_API_ACTION_MOVE_MOUSE ?
                     step->data.move_mouse.y : step->data.scroll.y);
            if (!jetkvm_api_action_point(screen, batch->coord_space,
                                         batch->image_width,
                                         batch->image_height, x, y,
                                         &exec->points[i])) {
                error->status = 200;
                error->code = -32602;
                snprintf(error->message, sizeof(error->message),
                         "step %u: the point %d,%d is outside the %dx%d "
                         "screenshot",
                         (unsigned)(i + 1U), x, y, space_w, space_h);
                return false;
            }
        } else if (step->type == JETKVM_API_ACTION_WAIT_FOR_SCREEN &&
                   step->data.wait_for_screen.has_region) {
            if (!jetkvm_api_screen_region(
                    screen, &step->data.wait_for_screen.region,
                    &exec->regions[i])) {
                error->status = 200;
                error->code = -32602;
                snprintf(error->message, sizeof(error->message),
                         "step %u: the region must be inside the %dx%d "
                         "screenshot",
                         (unsigned)(i + 1U), screen->view_width,
                         screen->view_height);
                return false;
            }
        } else if (step->type == JETKVM_API_ACTION_SCREENSHOT &&
                   step->data.screenshot.has_region) {
            if (!jetkvm_api_screen_region(screen, &step->data.screenshot.region,
                                          &exec->regions[i])) {
                error->status = 200;
                error->code = -32602;
                snprintf(error->message, sizeof(error->message),
                         "step %u: the region must be inside the %dx%d "
                         "screenshot",
                         (unsigned)(i + 1U), screen->view_width,
                         screen->view_height);
                return false;
            }
        }
    }
    return true;
}

static bool exec_type_text(const api_call_t *call,
                           const jetkvm_keyboard_layout_t *layout,
                           const jetkvm_api_key_hold_t *key_hold,
                           const char *text, size_t size,
                           jetkvm_hidrpc_macro_step_t *steps,
                           jetkvm_api_error_t *error)
{
    const bool held = jetkvm_api_key_hold_active(key_hold);
    size_t step_count = 0U;
    bool after_cr = false;
    size_t offset = 0U;
    for (;;) {
        uint32_t character = 0U;
        const size_t read = jetkvm_keyboard_text_next(
            (const uint8_t *)text + offset, size - offset, true, &after_cr,
            &character);
        if (read == 0U) {
            break;
        }
        offset += read;
        if (character == 0U) {
            continue;
        }
        jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX];
        const size_t stroke_count =
            jetkvm_keyboard_layout_strokes(layout, character, strokes);
        if (held) {
            for (size_t i = 0U; i < stroke_count; ++i) {
                if (!api_input_allowed(call, error)) {
                    return false;
                }
                jetkvm_api_key_hold_t combined = *key_hold;
                const uint8_t one[6] = { strokes[i].key };
                if (!jetkvm_api_key_hold_down(&combined, strokes[i].modifier,
                                              one)) {
                    set_error(error, 200, -32603,
                              "at most 6 keys can be held at once");
                    return false;
                }
                if (!submit_keyboard(combined.modifier, combined.keys, error)) {
                    return false;
                }
                api_delay_ms(ACTION_TYPE_DELAY_MS);
                if (!submit_keyboard(key_hold->modifier, key_hold->keys,
                                     error)) {
                    return false;
                }
                api_delay_ms(ACTION_TYPE_DELAY_MS);
            }
            continue;
        }
        if (step_count + 2U * stroke_count > JETKVM_HIDRPC_MACRO_MAX_STEPS) {
            if (!run_macro_steps(call, steps, step_count, error)) {
                return false;
            }
            step_count = 0U;
        }
        for (size_t i = 0U; i < stroke_count; ++i) {
            steps[step_count++] = (jetkvm_hidrpc_macro_step_t) {
                .modifier = strokes[i].modifier,
                .keys = { strokes[i].key },
                .delay_ms = ACTION_TYPE_DELAY_MS,
            };
            steps[step_count++] = (jetkvm_hidrpc_macro_step_t) {
                .delay_ms = ACTION_TYPE_DELAY_MS,
            };
        }
    }
    if (!held && step_count > 0U &&
        !run_macro_steps(call, steps, step_count, error)) {
        return false;
    }
    return true;
}

static bool exec_press_key(const api_call_t *call,
                           const jetkvm_api_key_hold_t *key_hold,
                           uint8_t modifier, const uint8_t keys[6], int repeat,
                           jetkvm_hidrpc_macro_step_t *steps,
                           jetkvm_api_error_t *error)
{
    if (jetkvm_api_key_hold_active(key_hold)) {
        for (int r = 0; r < repeat; ++r) {
            if (r > 0 && !api_input_allowed(call, error)) {
                return false;
            }
            jetkvm_api_key_hold_t combined = *key_hold;
            if (!jetkvm_api_key_hold_down(&combined, modifier, keys)) {
                set_error(error, 200, -32603,
                          "at most 6 keys can be held at once");
                return false;
            }
            if (!submit_keyboard(combined.modifier, combined.keys, error)) {
                return false;
            }
            api_delay_ms(ACTION_TYPE_DELAY_MS);
            if (!submit_keyboard(key_hold->modifier, key_hold->keys, error)) {
                return false;
            }
            api_delay_ms(ACTION_KEY_DELAY_MS);
        }
        return true;
    }
    for (int r = 0; r < repeat; ++r) {
        steps[2 * r] = (jetkvm_hidrpc_macro_step_t) {
            .modifier = modifier,
            .delay_ms = ACTION_TYPE_DELAY_MS,
        };
        memcpy(steps[2 * r].keys, keys, sizeof(steps[2 * r].keys));
        steps[2 * r + 1] = (jetkvm_hidrpc_macro_step_t) {
            .delay_ms = ACTION_KEY_DELAY_MS,
        };
    }
    return run_macro_steps(call, steps, 2U * (size_t)repeat, error);
}

static cJSON *new_step_entry(size_t index, jetkvm_api_action_type_t type)
{
    cJSON *entry = cJSON_CreateObject();
    if (!entry ||
        !cJSON_AddNumberToObject(entry, "step", (double)index) ||
        !cJSON_AddStringToObject(entry, "type",
                                 jetkvm_api_action_type_name(type)) ||
        !cJSON_AddBoolToObject(entry, "ok", true)) {
        cJSON_Delete(entry);
        return NULL;
    }
    return entry;
}

static bool add_shot_fields(cJSON *entry, const jetkvm_video_screenshot_t *shot)
{
    return cJSON_AddNumberToObject(entry, "width", shot->jpeg_width) &&
           cJSON_AddNumberToObject(entry, "height", shot->jpeg_height) &&
           cJSON_AddNumberToObject(entry, "screen_width",
                                   shot->source_width) &&
           cJSON_AddNumberToObject(entry, "screen_height",
                                   shot->source_height) &&
           cJSON_AddNumberToObject(entry, "bytes", (double)shot->jpeg_size);
}

static bool append_entry(cJSON *results, cJSON *entry,
                         jetkvm_api_error_t *error)
{
    if (!entry || !cJSON_AddItemToArray(results, entry)) {
        cJSON_Delete(entry);
        set_error(error, 200, -32603,
                  "the JetKVM has no memory free for this result");
        return false;
    }
    return true;
}

bool api_run_actions(api_call_t *call, const cJSON *params,
                     api_actions_outcome_t *outcome)
{
    const bool keep_screenshot = outcome->keep_screenshot;
    memset(outcome, 0, sizeof(*outcome));
    outcome->keep_screenshot = keep_screenshot;

    action_exec_t *exec = jetkvm_memory_policy_control_alloc(sizeof(*exec));
    if (exec == NULL) {
        set_error(&outcome->error, 200, -32603,
                  "the JetKVM has no memory free for this call");
        return false;
    }
    memset(exec, 0, sizeof(*exec));

    typing_layout_ctx_t typing = {
        .system = JETKVM_KEYBOARD_SYSTEM_WINDOWS,
    };
    typing.layout = jetkvm_control_typing_layout(NULL, &typing.system);

    char reason[sizeof(outcome->error.message)] = { 0 };
    if (!jetkvm_api_actions_parse(params, jetkvm_control_keyboard_key_usage,
                                  validate_type_text, &typing, &exec->batch,
                                  reason, sizeof(reason))) {
        set_error(&outcome->error, 200, -32602, reason);
        jetkvm_memory_policy_control_free(exec);
        return false;
    }

    jetkvm_api_screen_t screen = { 0 };
    if (exec->batch.needs_screen) {
        if (!probe_screen(&screen, &outcome->error) ||
            !validate_geometry(&screen, exec, &outcome->error)) {
            jetkvm_memory_policy_control_free(exec);
            return false;
        }
    }
    if (exec->batch.needs_pointer &&
        !check_absolute_mouse(call, &outcome->error)) {
        jetkvm_memory_policy_control_free(exec);
        return false;
    }

    cJSON *results = cJSON_CreateArray();
    if (results == NULL) {
        set_error(&outcome->error, 200, -32603,
                  "the JetKVM has no memory free for this result");
        jetkvm_memory_policy_control_free(exec);
        return false;
    }

    char activity_text[64];
    snprintf(activity_text, sizeof(activity_text), "Running %u action(s)",
             (unsigned)exec->batch.count);
    api_report_activity(call, activity_text, NULL, false, NULL);

    jetkvm_api_key_hold_t key_hold = { 0 };
    bool keyboard_dirty = false;
    bool mouse_button_dirty = false;
    int last_hid_x = 0;
    int last_hid_y = 0;
    size_t completed = 0U;
    size_t stopped_at = 0U;
    jetkvm_api_returned_image_hold_t image_hold = { 0 };
    bool failed = false;
    bool human_abort = false;
    bool timed_out_stop = false;
    uint32_t timed_out_ms = 0U;

    for (size_t i = 0U; i < exec->batch.count; ++i) {
        stopped_at = i;
        if (!api_input_allowed(call, &outcome->error)) {
            failed = true;
            human_abort = outcome->error.code == JETKVM_API_ERROR_PERSON_INPUT;
            break;
        }
        const jetkvm_api_action_step_t *step = &exec->batch.steps[i];
        cJSON *entry = new_step_entry(jetkvm_api_action_step_number(i),
                                      step->type);
        if (entry == NULL) {
            set_error(&outcome->error, 200, -32603,
                      "the JetKVM has no memory free for this result");
            failed = true;
            break;
        }

        switch (step->type) {
        case JETKVM_API_ACTION_TYPE_TEXT:
            keyboard_dirty = true;
            if (!exec_type_text(call, typing.layout, &key_hold,
                                step->data.type_text.text,
                                step->data.type_text.size, exec->macro_steps,
                                &outcome->error)) {
                failed = true;
            } else if (!cJSON_AddNumberToObject(
                           entry, "characters",
                           (double)step->data.type_text.characters)) {
                set_error(&outcome->error, 200, -32603,
                          "the JetKVM has no memory free for this result");
                failed = true;
            }
            break;

        case JETKVM_API_ACTION_PRESS_KEY:
            keyboard_dirty = true;
            if (!exec_press_key(call, &key_hold, step->data.press_key.modifier,
                                step->data.press_key.keys,
                                step->data.press_key.repeat, exec->macro_steps,
                                &outcome->error)) {
                failed = true;
            }
            break;

        case JETKVM_API_ACTION_KEY_DOWN:
            if (!jetkvm_api_key_hold_down(&key_hold,
                                          step->data.key_down.modifier,
                                          step->data.key_down.keys)) {
                set_error(&outcome->error, 200, -32603,
                          "at most 6 keys can be held at once");
                failed = true;
                break;
            }
            keyboard_dirty = true;
            if (!submit_keyboard(key_hold.modifier, key_hold.keys,
                                 &outcome->error)) {
                failed = true;
                break;
            }
            api_delay_ms(ACTION_TYPE_DELAY_MS);
            break;

        case JETKVM_API_ACTION_KEY_UP:
            if (step->data.key_up.release_all) {
                jetkvm_api_key_hold_clear(&key_hold);
            } else {
                jetkvm_api_key_hold_up(&key_hold, step->data.key_up.modifier,
                                       step->data.key_up.keys);
            }
            keyboard_dirty = true;
            if (!submit_keyboard(key_hold.modifier, key_hold.keys,
                                 &outcome->error)) {
                failed = true;
                break;
            }
            api_delay_ms(ACTION_TYPE_DELAY_MS);
            break;

        case JETKVM_API_ACTION_CLICK: {
            const jetkvm_api_point_t *pt = &exec->points[i];
            last_hid_x = pt->hid_x;
            last_hid_y = pt->hid_y;
            api_report_activity(call, "Clicked", pt, true, NULL);
            if (!submit_abs_mouse(pt->hid_x, pt->hid_y, 0U, &outcome->error)) {
                failed = true;
                break;
            }
            api_delay_ms(30U);
            for (int c = 0; c < step->data.click.count; ++c) {
                if (c > 0) {
                    api_delay_ms(70U);
                }
                if (!api_input_allowed(call, &outcome->error)) {
                    failed = true;
                    break;
                }
                mouse_button_dirty = true;
                if (!submit_abs_mouse(pt->hid_x, pt->hid_y,
                                      step->data.click.button_mask,
                                      &outcome->error)) {
                    failed = true;
                    break;
                }
                api_delay_ms(40U);
                if (!release_mouse(pt->hid_x, pt->hid_y,
                                   ACTION_RELEASE_ATTEMPTS)) {
                    set_error(&outcome->error, 200, -32603,
                              "the JetKVM could not send the input: its USB "
                              "connection to the computer is not ready");
                    failed = true;
                    break;
                }
                mouse_button_dirty = false;
            }
            if (!failed &&
                (!cJSON_AddNumberToObject(entry, "x", step->data.click.x) ||
                 !cJSON_AddNumberToObject(entry, "y", step->data.click.y))) {
                set_error(&outcome->error, 200, -32603,
                          "the JetKVM has no memory free for this result");
                failed = true;
            }
            break;
        }

        case JETKVM_API_ACTION_MOVE_MOUSE: {
            const jetkvm_api_point_t *pt = &exec->points[i];
            last_hid_x = pt->hid_x;
            last_hid_y = pt->hid_y;
            api_report_activity(call, "Moved the pointer", pt, false, NULL);
            if (!submit_abs_mouse(pt->hid_x, pt->hid_y, 0U, &outcome->error)) {
                failed = true;
            } else if (!cJSON_AddNumberToObject(entry, "x",
                                                step->data.move_mouse.x) ||
                       !cJSON_AddNumberToObject(entry, "y",
                                                step->data.move_mouse.y)) {
                set_error(&outcome->error, 200, -32603,
                          "the JetKVM has no memory free for this result");
                failed = true;
            }
            break;
        }

        case JETKVM_API_ACTION_SCROLL: {
            const jetkvm_api_point_t *pt = &exec->points[i];
            last_hid_x = pt->hid_x;
            last_hid_y = pt->hid_y;
            api_report_activity(call, "Scrolled", pt, false, NULL);
            if (!submit_abs_mouse(pt->hid_x, pt->hid_y, 0U, &outcome->error)) {
                failed = true;
                break;
            }
            api_delay_ms(30U);
            const jetkvm_hidrpc_event_t wheel = {
                .type = JETKVM_HIDRPC_EVENT_WHEEL_REPORT,
                .data.wheel = {
                    .wheel_x = step->data.scroll.wheel_x,
                    .wheel_y = step->data.scroll.wheel_y,
                },
            };
            for (int s = 0; s < step->data.scroll.amount; ++s) {
                if (!api_input_allowed(call, &outcome->error) ||
                    !submit_event(&wheel, &outcome->error)) {
                    failed = true;
                    break;
                }
                api_delay_ms(15U);
            }
            break;
        }

        case JETKVM_API_ACTION_WAIT_MS: {
            uint32_t remaining = step->data.wait_ms.ms;
            while (remaining > 0U) {
                const uint32_t slice = remaining > ACTION_WAIT_SLICE_MS ?
                    ACTION_WAIT_SLICE_MS : remaining;
                api_delay_ms(slice);
                remaining -= slice;
                if (!jetkvm_api_input_allowed(&call->identity,
                                              &outcome->error)) {
                    failed = true;
                    break;
                }
            }
            if (!failed &&
                !cJSON_AddNumberToObject(entry, "ms", step->data.wait_ms.ms)) {
                set_error(&outcome->error, 200, -32603,
                          "the JetKVM has no memory free for this result");
                failed = true;
            }
            break;
        }

        case JETKVM_API_ACTION_WAIT_FOR_SCREEN: {
            /* PSRAM holds at most one returned JPEG. A screenshot step owns
             * it; this wait then probes with no JPEG so it cannot swap that
             * frame. A wait may replace only an earlier wait. */
            const bool keep_jpeg = outcome->keep_screenshot &&
                jetkvm_api_returned_image_captures(&image_hold, step->type);
            if (keep_jpeg) {
                jetkvm_video_screenshot_free(&outcome->screenshot);
            }
            api_wait_options_t wait_opts = {
                .mode = step->data.wait_for_screen.mode,
                .timeout_ms = step->data.wait_for_screen.timeout_ms,
                .stable_ms = step->data.wait_for_screen.stable_ms,
                .threshold_permille =
                    step->data.wait_for_screen.threshold_permille,
                .no_jpeg = outcome->keep_screenshot && !keep_jpeg,
                .check_input = true,
                .shot = {
                    .jpeg_quality = step->data.wait_for_screen.quality,
                },
            };
            if (step->data.wait_for_screen.full_size) {
                wait_opts.shot.max_width =
                    JETKVM_VIDEO_SCREENSHOT_FULL_MAX_WIDTH;
                wait_opts.shot.max_height =
                    JETKVM_VIDEO_SCREENSHOT_FULL_MAX_HEIGHT;
            }
            if (step->data.wait_for_screen.has_region) {
                wait_opts.shot.crop_x = (uint16_t)exec->regions[i].x;
                wait_opts.shot.crop_y = (uint16_t)exec->regions[i].y;
                wait_opts.shot.crop_width = (uint16_t)exec->regions[i].width;
                wait_opts.shot.crop_height = (uint16_t)exec->regions[i].height;
            }
            jetkvm_video_screenshot_t captured = { 0 };
            uint32_t elapsed_ms = 0U;
            const char *shot_reason = NULL;
            const api_wait_outcome_t wait_res = api_wait_for_screen(
                call, &wait_opts, &captured, &elapsed_ms, &outcome->error,
                &shot_reason);
            if (wait_res == API_WAIT_AUTH_ERROR) {
                failed = true;
                break;
            }
            if (wait_res == API_WAIT_SCREENSHOT_ERROR) {
                set_error(&outcome->error, 200, -32603,
                          shot_reason ? shot_reason :
                                        "the JetKVM could not make the "
                                        "screenshot");
                failed = true;
                break;
            }
            if (wait_res == API_WAIT_TIMEOUT) {
                const bool stop = step->data.wait_for_screen.on_timeout ==
                                  JETKVM_API_ON_TIMEOUT_STOP;
                if (stop) {
                    cJSON *ok_false = cJSON_CreateFalse();
                    if (!ok_false ||
                        !cJSON_ReplaceItemInObjectCaseSensitive(entry, "ok",
                                                                ok_false)) {
                        cJSON_Delete(ok_false);
                        set_error(&outcome->error, 200, -32603,
                                  "the JetKVM has no memory free for this "
                                  "result");
                        failed = true;
                        break;
                    }
                }
                if (!cJSON_AddBoolToObject(entry, "changed", false) ||
                    !cJSON_AddBoolToObject(entry, "timed_out", true) ||
                    !cJSON_AddNumberToObject(entry, "elapsed_ms", elapsed_ms)) {
                    set_error(&outcome->error, 200, -32603,
                              "the JetKVM has no memory free for this result");
                    failed = true;
                    break;
                }
                if (stop) {
                    if (!append_entry(results, entry, &outcome->error)) {
                        entry = NULL;
                        failed = true;
                        break;
                    }
                    entry = NULL;
                    outcome->error.status = 504;
                    outcome->error.code = JETKVM_API_ERROR_SCREEN_TIMEOUT;
                    timed_out_stop = true;
                    timed_out_ms = step->data.wait_for_screen.timeout_ms;
                    failed = true;
                }
                break;
            }
            if (step->data.wait_for_screen.has_region &&
                (captured.source_width != screen.source_width ||
                 captured.source_height != screen.source_height)) {
                jetkvm_video_screenshot_free(&captured);
                set_error(&outcome->error, 200, -32603,
                          "the screen changed its resolution. Try again");
                failed = true;
                break;
            }
            if (!cJSON_AddBoolToObject(entry, "changed", true) ||
                !cJSON_AddBoolToObject(entry, "timed_out", false) ||
                !cJSON_AddNumberToObject(entry, "elapsed_ms", elapsed_ms) ||
                (captured.jpeg != NULL && !add_shot_fields(entry, &captured))) {
                jetkvm_video_screenshot_free(&captured);
                set_error(&outcome->error, 200, -32603,
                          "the JetKVM has no memory free for this result");
                failed = true;
                break;
            }
            if (keep_jpeg) {
                outcome->screenshot = captured;
                outcome->screenshot_is_region =
                    step->data.wait_for_screen.has_region;
                outcome->screenshot_screen = screen;
                outcome->screenshot_source = exec->regions[i];
                jetkvm_api_returned_image_note(&image_hold, step->type, i);
            } else {
                jetkvm_video_screenshot_free(&captured);
            }
            break;
        }

        case JETKVM_API_ACTION_SCREENSHOT: {
            const bool keep_jpeg = outcome->keep_screenshot &&
                jetkvm_api_returned_image_captures(&image_hold, step->type);
            if (keep_jpeg) {
                jetkvm_video_screenshot_free(&outcome->screenshot);
            }
            jetkvm_video_screenshot_request_t shot_req = {
                .jpeg_quality = step->data.screenshot.quality,
            };
            if (step->data.screenshot.full_size) {
                shot_req.max_width = JETKVM_VIDEO_SCREENSHOT_FULL_MAX_WIDTH;
                shot_req.max_height = JETKVM_VIDEO_SCREENSHOT_FULL_MAX_HEIGHT;
            }
            if (step->data.screenshot.has_region) {
                shot_req.crop_x = (uint16_t)exec->regions[i].x;
                shot_req.crop_y = (uint16_t)exec->regions[i].y;
                shot_req.crop_width = (uint16_t)exec->regions[i].width;
                shot_req.crop_height = (uint16_t)exec->regions[i].height;
            }
            jetkvm_video_screenshot_t captured = { 0 };
            const char *shot_reason = api_screenshot(&shot_req, &captured);
            if (shot_reason != NULL) {
                set_error(&outcome->error, 200, -32603, shot_reason);
                failed = true;
                break;
            }
            if (step->data.screenshot.has_region &&
                (captured.source_width != screen.source_width ||
                 captured.source_height != screen.source_height)) {
                jetkvm_video_screenshot_free(&captured);
                set_error(&outcome->error, 200, -32603,
                          "the screen changed its resolution. Try again");
                failed = true;
                break;
            }
            if (!add_shot_fields(entry, &captured)) {
                jetkvm_video_screenshot_free(&captured);
                set_error(&outcome->error, 200, -32603,
                          "the JetKVM has no memory free for this result");
                failed = true;
                break;
            }
            if (keep_jpeg) {
                outcome->screenshot = captured;
                outcome->screenshot_is_region =
                    step->data.screenshot.has_region;
                outcome->screenshot_screen = screen;
                outcome->screenshot_source = exec->regions[i];
                jetkvm_api_returned_image_note(&image_hold, step->type, i);
            } else {
                jetkvm_video_screenshot_free(&captured);
            }
            break;
        }
        }

        if (failed) {
            cJSON_Delete(entry);
            human_abort = outcome->error.code == JETKVM_API_ERROR_PERSON_INPUT;
            break;
        }
        if (!append_entry(results, entry, &outcome->error)) {
            failed = true;
            break;
        }
        completed = i + 1U;
    }

    /* Single guaranteed release-all cleanup path so held keys or mouse buttons
     * are never left stuck on completion, step error, or human takeover. */
    const int release_attempts = human_abort ? 1 : ACTION_RELEASE_ATTEMPTS;
    if (keyboard_dirty) {
        (void)release_keyboard(release_attempts);
        jetkvm_api_key_hold_clear(&key_hold);
    }
    if (mouse_button_dirty) {
        (void)release_mouse(last_hid_x, last_hid_y, release_attempts);
    }

    const size_t total = exec->batch.count;
    jetkvm_memory_policy_control_free(exec);

    if (!failed) {
        cJSON *summary = cJSON_CreateObject();
        if (!summary ||
            !cJSON_AddBoolToObject(summary, "ok", true) ||
            !cJSON_AddNumberToObject(summary, "completed", (double)completed) ||
            !cJSON_AddNumberToObject(summary, "total", (double)total) ||
            !cJSON_AddItemToObject(summary, "results", results)) {
            cJSON_Delete(summary);
            cJSON_Delete(results);
            jetkvm_video_screenshot_free(&outcome->screenshot);
            set_error(&outcome->error, 200, -32603,
                      "the JetKVM has no memory free for this result");
            return false;
        }
        outcome->result = summary;
        return true;
    }

    jetkvm_video_screenshot_free(&outcome->screenshot);
    const unsigned step_number = jetkvm_api_action_step_number(stopped_at);
    char base_msg[sizeof(outcome->error.message)];
    snprintf(base_msg, sizeof(base_msg), "%s", outcome->error.message);
    if (timed_out_stop) {
        jetkvm_api_action_timeout_error(step_number, (unsigned)total,
                                        timed_out_ms, &outcome->error);
    } else if (human_abort) {
        snprintf(outcome->error.message, sizeof(outcome->error.message),
                 "%.200s (stopped before step %u of %u)", base_msg,
                 step_number, (unsigned)total);
    } else {
        snprintf(outcome->error.message, sizeof(outcome->error.message),
                 "step %u of %u failed: %.200s", step_number,
                 (unsigned)total, base_msg);
    }

    cJSON *data = cJSON_CreateObject();
    if (data &&
        cJSON_AddNumberToObject(data, "stopped_at", (double)step_number) &&
        cJSON_AddNumberToObject(data, "completed", (double)completed) &&
        cJSON_AddNumberToObject(data, "total", (double)total) &&
        cJSON_AddItemToObject(data, "results", results)) {
        outcome->error_data = data;
    } else {
        cJSON_Delete(data);
        cJSON_Delete(results);
    }
    return false;
}
