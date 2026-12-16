/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "api_server.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "jetkvm_hid_input.h"
#include "jetkvm_keyboard_layout.h"
#include "jetkvm_memory_policy.h"
#include "jetkvm_ota.h"
#include "mbedtls/base64.h"
#include "webrtc_api_screen.h"

#define MCP_SETTLE_DELAY_MS 120U
#define MCP_SETTLE_INTERVAL_MS 80U
#define MCP_SETTLE_TIMEOUT_US 1200000LL
#define MCP_TYPE_DELAY_MS 20U
#define MCP_KEY_DELAY_MS 50U
#define MCP_MAX_SCROLL 30
#define MCP_MAX_KEY_REPEAT 50
#define MCP_MAX_TYPE_TEXT 2000U
#define MCP_DRAG_STEPS 12
#define MCP_RELEASE_ATTEMPTS 10
/* A multiple of 3, so every chunk but the last has no padding. */
#define MCP_BASE64_INPUT_BYTES 3072U

static const char *TAG = "api_mcp";

static const char MCP_INSTRUCTIONS[] =
    "This server operates the computer that is connected to a JetKVM, "
    "through its screen, keyboard and mouse. Start with the screenshot tool. "
    "All coordinates are pixels in the screenshot image. Each action returns "
    "a new screenshot. A person can watch the screen, and can take control "
    "of the keyboard and mouse at any time. When OS Services reads the "
    "screen, a result with a screenshot also lists the windows and the "
    "controls of the focused window, one per line with x,y and "
    "widthxheight in screenshot pixels. * marks the focused window, and "
    "indentation shows nesting. For exact text, use copy_text, paste_text "
    "and terminal; they need OS Services on the connected computer.";

static const char *const MCP_PROTOCOL_VERSIONS[] = {
    "2025-06-18", "2025-03-26", "2024-11-05",
};

typedef struct {
    bool is_error;
    bool keep_long_text_on_error;
    char text[640];
    /* A text too long for `text`; it replaces it. It is long_text_heap, or
     * a string of long_text_json. */
    const char *long_text;
    char *long_text_heap;
    cJSON *long_text_json;
    const char *note;
    jetkvm_video_screenshot_t screenshot;
    /* The screen elements after the screenshot, in PSRAM. */
    char *elements;
} tool_result_t;

typedef struct {
    api_call_t *call;
    const cJSON *args;
    tool_result_t *result;
} tool_run_t;

typedef bool (*tool_fn)(tool_run_t *run);

static webrtc_transport_screen_elements_t s_screen_elements;

void webrtc_transport_set_screen_elements(
    webrtc_transport_screen_elements_t elements)
{
    s_screen_elements = elements;
}

/* area is in pixels of a picture of picture_width x picture_height; four
 * zeros: all of it. */
static void add_elements(tool_run_t *run, int picture_width,
                         int picture_height, const uint16_t area[4])
{
    const jetkvm_video_screenshot_t *shot = &run->result->screenshot;
    if (s_screen_elements && shot->jpeg) {
        run->result->elements =
            s_screen_elements((uint16_t)picture_width,
                              (uint16_t)picture_height, area, !shot->guest);
    }
}

static void add_screen_elements(tool_run_t *run)
{
    static const uint16_t whole[4] = { 0 };
    add_elements(run, run->result->screenshot.width,
                 run->result->screenshot.height, whole);
}

static bool fail(tool_run_t *run, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(run->result->text, sizeof(run->result->text), format, arguments);
    va_end(arguments);
    return false;
}

static bool done(tool_run_t *run, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(run->result->text, sizeof(run->result->text), format, arguments);
    va_end(arguments);
    return true;
}

static bool arg_number(tool_run_t *run, const char *name, int *value)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(run->args, name);
    if (!cJSON_IsNumber(item) || item->valuedouble < -1e9 ||
        item->valuedouble > 1e9) {
        return fail(run, "%s must be a number", name);
    }
    *value = (int)item->valuedouble;
    return true;
}

static bool arg_number_or(tool_run_t *run, const char *name, int fallback,
                          int *value)
{
    if (!cJSON_GetObjectItemCaseSensitive(run->args, name)) {
        *value = fallback;
        return true;
    }
    return arg_number(run, name, value);
}

static bool arg_uint_range_or(tool_run_t *run, const char *name,
                              uint32_t min_value, uint32_t max_value,
                              uint32_t fallback, uint32_t *value)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(run->args, name);
    if (item == NULL) {
        *value = fallback;
        return true;
    }
    if (!cJSON_IsNumber(item) ||
        !(item->valuedouble >= (double)min_value &&
          item->valuedouble <= (double)max_value) ||
        (double)(uint32_t)item->valuedouble != item->valuedouble) {
        return fail(run, "%s must be an integer from %u to %u", name,
                    (unsigned)min_value, (unsigned)max_value);
    }
    *value = (uint32_t)item->valuedouble;
    return true;
}

typedef struct {
    bool take_screenshot;
    bool has_wait;
    jetkvm_api_wait_mode_t wait_mode;
    uint32_t timeout_ms;
    uint32_t stable_ms;
} action_screenshot_opts_t;

static bool parse_action_screenshot_opts(tool_run_t *run,
                                         action_screenshot_opts_t *opts)
{
    *opts = (action_screenshot_opts_t) {
        .take_screenshot = true,
        .has_wait = false,
        .wait_mode = JETKVM_API_WAIT_NONE,
        .timeout_ms = JETKVM_API_WAIT_TIMEOUT_DEFAULT_MS,
        .stable_ms = JETKVM_API_WAIT_STABLE_DEFAULT_MS,
    };
    const cJSON *shot_item =
        cJSON_GetObjectItemCaseSensitive(run->args, "screenshot");
    if (shot_item != NULL) {
        if (!cJSON_IsBool(shot_item)) {
            return fail(run, "screenshot must be a boolean");
        }
        opts->take_screenshot = cJSON_IsTrue(shot_item);
    }
    const cJSON *wait_item =
        cJSON_GetObjectItemCaseSensitive(run->args, "wait");
    if (wait_item != NULL) {
        if (!cJSON_IsString(wait_item) || wait_item->valuestring[0] == '\0' ||
            !jetkvm_api_wait_mode_parse(wait_item->valuestring, true,
                                        &opts->wait_mode)) {
            return fail(run, "wait must be none, change or stable");
        }
        opts->has_wait = true;
    }
    return arg_uint_range_or(run, "timeout_ms", 0U,
                             JETKVM_API_WAIT_TIMEOUT_MAX_MS,
                             JETKVM_API_WAIT_TIMEOUT_DEFAULT_MS,
                             &opts->timeout_ms) &&
           arg_uint_range_or(run, "stable_ms", 0U,
                             JETKVM_API_WAIT_TIMEOUT_MAX_MS,
                             JETKVM_API_WAIT_STABLE_DEFAULT_MS,
                             &opts->stable_ms);
}

static const char *arg_text(const tool_run_t *run, const char *name,
                            const char *fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(run->args, name);
    return cJSON_IsString(item) && item->valuestring[0] != '\0' ?
        item->valuestring : fallback;
}

static void activity(const tool_run_t *run, const char *action)
{
    api_report_activity(run->call, action, NULL, false, NULL);
}

/* Runs a JSON-RPC method of the JetKVM. `params` is consumed. With
 * `as_token` the role of the token and the priority of a person apply; a
 * tool reads the state that it needs without them. false with the reason in
 * `error`; else *result is the result, which the caller deletes. */
static bool call_method(tool_run_t *run, const char *method, cJSON *params,
                        bool as_token, cJSON **result, char *error,
                        size_t error_capacity)
{
    *result = NULL;
    jetkvm_api_error_t refused;
    if (as_token && !api_method_allowed(run->call, method, &refused)) {
        cJSON_Delete(params);
        snprintf(error, error_capacity, "%s", refused.message);
        return false;
    }
    cJSON *request = cJSON_CreateObject();
    bool built = request &&
        cJSON_AddStringToObject(request, "jsonrpc", "2.0") &&
        cJSON_AddNumberToObject(request, "id", 1) &&
        cJSON_AddStringToObject(request, "method", method);
    if (params) {
        if (built && cJSON_AddItemToObject(request, "params", params)) {
            params = NULL;
        } else {
            built = false;
        }
    }
    cJSON_Delete(params);
    char *text = built ? cJSON_PrintUnformatted(request) : NULL;
    cJSON_Delete(request);
    const char *reply = NULL;
    size_t reply_size = 0;
    cJSON *parsed = NULL;
    if (text && api_rpc_run(run->call, text, strlen(text), &reply,
                            &reply_size)) {
        parsed = cJSON_ParseWithLength(reply, reply_size);
    }
    cJSON_free(text);
    if (!parsed) {
        snprintf(error, error_capacity,
                 "the JetKVM did not answer the method %s", method);
        return false;
    }
    const cJSON *failure = cJSON_GetObjectItemCaseSensitive(parsed, "error");
    if (failure) {
        const cJSON *message =
            cJSON_GetObjectItemCaseSensitive(failure, "message");
        const cJSON *data = cJSON_GetObjectItemCaseSensitive(failure, "data");
        if (cJSON_IsString(data) && data->valuestring[0] != '\0' && as_token) {
            snprintf(error, error_capacity, "%s: %s",
                     cJSON_IsString(message) ? message->valuestring : "Error",
                     data->valuestring);
        } else {
            const cJSON *reason = cJSON_IsString(data) ? data : message;
            snprintf(error, error_capacity, "%s",
                     cJSON_IsString(reason) ? reason->valuestring : "Error");
        }
        cJSON_Delete(parsed);
        return false;
    }
    *result = cJSON_DetachItemFromObjectCaseSensitive(parsed, "result");
    cJSON_Delete(parsed);
    if (!*result) {
        snprintf(error, error_capacity,
                 "the JetKVM did not answer the method %s", method);
        return false;
    }
    return true;
}

static bool screen_view(tool_run_t *run, jetkvm_api_screen_t *screen)
{
    const jetkvm_video_screenshot_request_t probe = {
        .sizes_only = true,
    };
    jetkvm_video_screenshot_t screenshot = { 0 };
    const char *reason = api_screenshot(&probe, &screenshot);
    if (reason) {
        return fail(run, "%s", reason);
    }
    *screen = (jetkvm_api_screen_t) {
        .source_width = screenshot.source_width,
        .source_height = screenshot.source_height,
        .shown_width = screenshot.shown_width,
        .shown_height = screenshot.shown_height,
        .view_width = screenshot.width,
        .view_height = screenshot.height,
    };
    return true;
}

typedef struct {
    int x;
    int y;
    jetkvm_api_point_t at;
} tool_point_t;

static bool arg_point(tool_run_t *run, const jetkvm_api_screen_t *screen,
                      const char *x_name, const char *y_name,
                      tool_point_t *point)
{
    if (!arg_number(run, x_name, &point->x) ||
        !arg_number(run, y_name, &point->y)) {
        return false;
    }
    if (!jetkvm_api_screen_point(screen, point->x, point->y, &point->at)) {
        return fail(run, "the point %d,%d is outside the %dx%d screenshot",
                    point->x, point->y, screen->view_width,
                    screen->view_height);
    }
    return true;
}

static const char *settled_screenshot(jetkvm_video_screenshot_t *screenshot)
{
    api_delay_ms(MCP_SETTLE_DELAY_MS);
    /* Each probe costs the video stream a frame, so the probe that finds
     * the screen unchanged also gives the JPEG. */
    jetkvm_video_screenshot_request_t probe = {
        .fingerprint_only = true,
        .settle_ms = (uint16_t)(MCP_SETTLE_TIMEOUT_US / 1000),
    };
    const int64_t deadline = esp_timer_get_time() + MCP_SETTLE_TIMEOUT_US;
    for (;;) {
        const char *reason = api_screenshot(&probe, screenshot);
        if (reason || screenshot->jpeg) {
            return reason;
        }
        if (esp_timer_get_time() > deadline) {
            break;
        }
        probe.jpeg_if_unchanged = true;
        probe.unchanged_fingerprint = screenshot->fingerprint;
        api_delay_ms(MCP_SETTLE_INTERVAL_MS);
    }
    const jetkvm_video_screenshot_request_t whole = { 0 };
    return api_screenshot(&whole, screenshot);
}

static bool after_action_v(tool_run_t *run,
                           const action_screenshot_opts_t *opts,
                           const char *format, va_list arguments)
{
    char text[sizeof(run->result->text)];
    vsnprintf(text, sizeof(text), format, arguments);
    if (opts == NULL || (opts->take_screenshot && !opts->has_wait)) {
        const char *reason = settled_screenshot(&run->result->screenshot);
        if (reason) {
            return done(run, "%s No screenshot: %s.", text, reason);
        }
        add_screen_elements(run);
        return done(run, "%s", text);
    }
    if (!opts->take_screenshot &&
        (!opts->has_wait || opts->wait_mode == JETKVM_API_WAIT_NONE)) {
        return done(run, "%s", text);
    }
    if (opts->take_screenshot && opts->wait_mode == JETKVM_API_WAIT_NONE) {
        const jetkvm_video_screenshot_request_t whole = { 0 };
        const char *reason = api_screenshot(&whole, &run->result->screenshot);
        if (reason) {
            return done(run, "%s No screenshot: %s.", text, reason);
        }
        add_screen_elements(run);
        return done(run, "%s", text);
    }
    const api_wait_options_t wait_options = {
        .mode = opts->wait_mode,
        .timeout_ms = opts->timeout_ms,
        .stable_ms = opts->stable_ms,
        .threshold_permille = JETKVM_API_WAIT_THRESHOLD_DEFAULT_PERMILLE,
        .no_jpeg = !opts->take_screenshot,
    };
    jetkvm_api_error_t auth_error = { 0 };
    const char *reason = NULL;
    const api_wait_outcome_t outcome = api_wait_for_screen(
        run->call, &wait_options, &run->result->screenshot, NULL, &auth_error,
        &reason);
    if (outcome == API_WAIT_AUTH_ERROR) {
        return fail(run, "%s", auth_error.message);
    }
    if (outcome == API_WAIT_TIMEOUT) {
        return done(run, "%s Screen wait timed out after %u ms.", text,
                    (unsigned)opts->timeout_ms);
    }
    if (outcome == API_WAIT_SCREENSHOT_ERROR) {
        return done(run, "%s No screenshot: %s.", text,
                    reason ? reason :
                             "the JetKVM could not make the screenshot");
    }
    if (opts->take_screenshot) {
        add_screen_elements(run);
    }
    return done(run, "%s", text);
}

static bool after_action_with(tool_run_t *run,
                              const action_screenshot_opts_t *opts,
                              const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    bool ok = after_action_v(run, opts, format, arguments);
    va_end(arguments);
    return ok;
}

static bool after_action(tool_run_t *run, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    bool ok = after_action_v(run, NULL, format, arguments);
    va_end(arguments);
    return ok;
}

static bool input_allowed(tool_run_t *run)
{
    jetkvm_api_error_t error;
    if (api_input_allowed(run->call, &error)) {
        return true;
    }
    return fail(run, "%s", error.message);
}

static bool send_failed(tool_run_t *run)
{
    return fail(run, "the JetKVM could not send the input: its USB "
                     "connection to the computer is not ready");
}

static bool send_event(tool_run_t *run, const jetkvm_hidrpc_event_t *event)
{
    if (jetkvm_hid_input_submit_local_event(event) ==
        JETKVM_HID_INPUT_SUBMIT_ACCEPTED) {
        return true;
    }
    return send_failed(run);
}

static bool abs_mouse(tool_run_t *run, int x, int y, uint8_t buttons)
{
    const jetkvm_hidrpc_event_t event = {
        .type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT,
        .data.abs_mouse = { .x = x, .y = y, .buttons = buttons },
    };
    return send_event(run, &event);
}

static bool pointer(tool_run_t *run, int x, int y)
{
    if (!input_allowed(run)) {
        return false;
    }
    cJSON *devices = NULL;
    char error[160];
    if (!call_method(run, "getUsbDevices", NULL, false, &devices, error,
                     sizeof(error))) {
        return fail(run, "%s", error);
    }
    bool absolute = cJSON_IsTrue(
        cJSON_GetObjectItemCaseSensitive(devices, "absolute_mouse"));
    cJSON_Delete(devices);
    if (!absolute) {
        return fail(run, "the pointer needs the absolute mouse, and it is "
                         "off. A person can turn it on in the USB device "
                         "settings of the JetKVM");
    }
    return abs_mouse(run, x, y, 0);
}

/* A full input queue refuses a report for a moment. A button that stays
 * down at the host changes each later click into a drag. */
static bool release_buttons(int x, int y, int attempts)
{
    const jetkvm_hidrpc_event_t release = {
        .type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT,
        .data.abs_mouse = { .x = x, .y = y },
    };
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (attempt > 0) {
            api_delay_ms(20);
        }
        if (jetkvm_hid_input_submit_local_event(&release) ==
            JETKVM_HID_INPUT_SUBMIT_ACCEPTED) {
            return true;
        }
    }
    return false;
}

static bool tool_click(tool_run_t *run)
{
    static const char *const names[] = { "left", "right", "middle" };
    static const char *const verbs[] = {
        "Clicked", "Right-clicked", "Middle-clicked",
    };
    static const uint8_t masks[] = { 1, 2, 4 };
    jetkvm_api_screen_t screen;
    tool_point_t at;
    if (!screen_view(run, &screen) ||
        !arg_point(run, &screen, "x", "y", &at)) {
        return false;
    }
    const char *name = arg_text(run, "button", "left");
    size_t button = 0;
    while (button < 3 && strcmp(names[button], name) != 0) {
        ++button;
    }
    if (button == 3) {
        return fail(run, "button must be left, right or middle");
    }
    int count = 1;
    if (!arg_number_or(run, "count", 1, &count) || count < 1 || count > 3) {
        return fail(run, "count must be 1, 2 or 3");
    }
    action_screenshot_opts_t opts;
    if (!parse_action_screenshot_opts(run, &opts)) {
        return false;
    }
    char action[96];
    if (count > 1) {
        snprintf(action, sizeof(action), "%s %d times at %d, %d",
                 verbs[button], count, at.at.screen_x, at.at.screen_y);
    } else {
        snprintf(action, sizeof(action), "%s at %d, %d", verbs[button],
                 at.at.screen_x, at.at.screen_y);
    }
    api_report_activity(run->call, action, &at.at, true, NULL);

    if (!pointer(run, at.at.hid_x, at.at.hid_y)) {
        return false;
    }
    api_delay_ms(30);
    for (int i = 0; i < count; ++i) {
        if (i > 0) {
            api_delay_ms(70);
        }
        if (!input_allowed(run)) {
            return false;
        }
        if (!abs_mouse(run, at.at.hid_x, at.at.hid_y, masks[button])) {
            return false;
        }
        api_delay_ms(40);
        if (!release_buttons(at.at.hid_x, at.at.hid_y,
                             MCP_RELEASE_ATTEMPTS)) {
            return send_failed(run);
        }
    }
    return after_action_with(run, &opts,
                             "Clicked the %s button %d time(s) at %d,%d.",
                             name, count, at.x, at.y);
}

static bool tool_move(tool_run_t *run)
{
    jetkvm_api_screen_t screen;
    tool_point_t at;
    action_screenshot_opts_t opts;
    if (!screen_view(run, &screen) ||
        !arg_point(run, &screen, "x", "y", &at) ||
        !parse_action_screenshot_opts(run, &opts)) {
        return false;
    }
    char action[64];
    snprintf(action, sizeof(action), "Moved the pointer to %d, %d",
             at.at.screen_x, at.at.screen_y);
    api_report_activity(run->call, action, &at.at, false, NULL);
    if (!pointer(run, at.at.hid_x, at.at.hid_y)) {
        return false;
    }
    return after_action_with(run, &opts, "Moved the pointer to %d,%d.", at.x,
                             at.y);
}

static bool tool_drag(tool_run_t *run)
{
    jetkvm_api_screen_t screen;
    tool_point_t from;
    tool_point_t to;
    action_screenshot_opts_t opts;
    if (!screen_view(run, &screen) ||
        !arg_point(run, &screen, "from_x", "from_y", &from) ||
        !arg_point(run, &screen, "to_x", "to_y", &to) ||
        !parse_action_screenshot_opts(run, &opts)) {
        return false;
    }
    char action[64];
    snprintf(action, sizeof(action), "Dragged from %d, %d", from.at.screen_x,
             from.at.screen_y);
    api_report_activity(run->call, action, &from.at, true, NULL);
    if (!pointer(run, from.at.hid_x, from.at.hid_y)) {
        return false;
    }
    api_delay_ms(40);
    int x = from.at.hid_x;
    int y = from.at.hid_y;
    for (int i = 0; i <= MCP_DRAG_STEPS; ++i) {
        if (!input_allowed(run)) {
            /* The reason of the refusal stays in the result. One attempt:
             * the person can hold a button a moment later. */
            if (i > 0) {
                (void)release_buttons(x, y, 1);
            }
            return false;
        }
        const int next_x = from.at.hid_x +
            (to.at.hid_x - from.at.hid_x) * i / MCP_DRAG_STEPS;
        const int next_y = from.at.hid_y +
            (to.at.hid_y - from.at.hid_y) * i / MCP_DRAG_STEPS;
        if (!abs_mouse(run, next_x, next_y, 1)) {
            if (i > 0) {
                (void)release_buttons(x, y, MCP_RELEASE_ATTEMPTS);
            }
            return false;
        }
        x = next_x;
        y = next_y;
        api_delay_ms(20);
    }
    if (!release_buttons(to.at.hid_x, to.at.hid_y, MCP_RELEASE_ATTEMPTS)) {
        return send_failed(run);
    }
    snprintf(action, sizeof(action), "Dragged to %d, %d", to.at.screen_x,
             to.at.screen_y);
    api_report_activity(run->call, action, &to.at, true, &from.at);
    return after_action_with(run, &opts, "Dragged from %d,%d to %d,%d.",
                             from.x, from.y, to.x, to.y);
}

static bool tool_scroll(tool_run_t *run)
{
    jetkvm_api_screen_t screen;
    tool_point_t at;
    if (!screen_view(run, &screen) ||
        !arg_point(run, &screen, "x", "y", &at)) {
        return false;
    }
    int amount = 3;
    if (!arg_number_or(run, "amount", 3, &amount) || amount < 1 ||
        amount > MCP_MAX_SCROLL) {
        return fail(run, "amount must be 1 to %d", MCP_MAX_SCROLL);
    }
    jetkvm_hidrpc_event_t wheel = {
        .type = JETKVM_HIDRPC_EVENT_WHEEL_REPORT,
    };
    const char *direction = arg_text(run, "direction", "");
    if (strcmp(direction, "down") == 0) {
        wheel.data.wheel.wheel_y = -1;
    } else if (strcmp(direction, "up") == 0) {
        wheel.data.wheel.wheel_y = 1;
    } else if (strcmp(direction, "right") == 0) {
        wheel.data.wheel.wheel_x = 1;
    } else if (strcmp(direction, "left") == 0) {
        wheel.data.wheel.wheel_x = -1;
    } else {
        return fail(run, "direction must be up, down, left or right");
    }
    action_screenshot_opts_t opts;
    if (!parse_action_screenshot_opts(run, &opts)) {
        return false;
    }
    char action[32];
    snprintf(action, sizeof(action), "Scrolled %s", direction);
    api_report_activity(run->call, action, &at.at, false, NULL);
    if (!pointer(run, at.at.hid_x, at.at.hid_y)) {
        return false;
    }
    api_delay_ms(30);
    for (int i = 0; i < amount; ++i) {
        if (!input_allowed(run) || !send_event(run, &wheel)) {
            return false;
        }
        api_delay_ms(15);
    }
    return after_action_with(
        run, &opts,
        "Turned the wheel %s %d step(s) at %d,%d. If the content moved the "
        "wrong way or did not move, the computer has natural scrolling: use "
        "the opposite direction.",
        direction, amount, at.x, at.y);
}

static bool run_keys(tool_run_t *run, const jetkvm_hidrpc_macro_step_t *steps,
                     size_t count)
{
    if (!input_allowed(run)) {
        return false;
    }
    uint32_t macro = 0U;
    switch (jetkvm_hid_input_submit_token_macro(steps, (uint32_t)count,
                                                &macro)) {
    case JETKVM_HID_INPUT_SUBMIT_ACCEPTED:
        break;
    case JETKVM_HID_INPUT_SUBMIT_BUSY:
    case JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE:
        return fail(run, "The keyboard is in use by a paste or a macro. "
                         "Wait a few seconds and try again.");
    default:
        return fail(run, "the JetKVM could not send the input: its USB "
                         "connection to the computer is not ready");
    }
    uint32_t steps_ms = 0U;
    for (size_t i = 0; i < count; ++i) {
        steps_ms += steps[i].delay_ms;
    }
    jetkvm_api_error_t error;
    if (!api_wait_token_macro(run->call, macro, steps_ms, &error)) {
        return fail(run, "%s", error.message);
    }
    return true;
}

static size_t utf8_characters(const char *text)
{
    size_t count = 0;
    for (const unsigned char *c = (const unsigned char *)text; *c; ++c) {
        count += (*c & 0xC0U) != 0x80U;
    }
    return count;
}

static bool tool_type_text(tool_run_t *run)
{
    const char *text = arg_text(run, "text", "");
    const size_t size = strlen(text);
    if (size == 0) {
        return fail(run, "text must not be empty");
    }
    if (!jetkvm_utf8_valid((const uint8_t *)text, size)) {
        return fail(run, "text must be valid UTF-8");
    }
    const size_t characters = utf8_characters(text);
    if (characters > MCP_MAX_TYPE_TEXT) {
        return fail(run, "text must have at most %u characters. Send the "
                         "rest in a second call", MCP_MAX_TYPE_TEXT);
    }
    action_screenshot_opts_t opts;
    if (!parse_action_screenshot_opts(run, &opts)) {
        return false;
    }
    jetkvm_keyboard_system_t system = JETKVM_KEYBOARD_SYSTEM_WINDOWS;
    const jetkvm_keyboard_layout_t *layout =
        jetkvm_control_typing_layout(NULL, &system);
    if (!layout) {
        return fail(run, "the keyboard layout of the JetKVM is unavailable");
    }
    char layout_name[JETKVM_CONTROL_KEYBOARD_LAYOUT_CAPACITY + 16U];
    snprintf(layout_name, sizeof(layout_name), "%s layout for %s",
             jetkvm_keyboard_layout_id(layout),
             jetkvm_keyboard_system_name(system));

    jetkvm_hidrpc_macro_step_t steps[JETKVM_HIDRPC_MACRO_MAX_STEPS];
    for (int pass = 0; pass < 2; ++pass) {
        size_t step_count = 0;
        bool after_cr = false;
        size_t offset = 0;
        for (;;) {
            uint32_t character = 0;
            size_t read = jetkvm_keyboard_text_next(
                (const uint8_t *)text + offset, size - offset, true,
                &after_cr, &character);
            if (read == 0) {
                break;
            }
            offset += read;
            if (character == 0) {
                continue;
            }
            jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX];
            size_t stroke_count =
                jetkvm_keyboard_layout_strokes(layout, character, strokes);
            if (stroke_count == 0) {
                return fail(run, "the character U+%04X at byte %u of the "
                                 "text is not on the keyboard of the JetKVM "
                                 "(%s). Use paste_text",
                            (unsigned)character, (unsigned)(offset - read),
                            layout_name);
            }
            if (pass == 0) {
                continue;
            }
            if (step_count + 2U * stroke_count > JETKVM_HIDRPC_MACRO_MAX_STEPS) {
                if (!run_keys(run, steps, step_count)) {
                    return false;
                }
                step_count = 0;
            }
            for (size_t i = 0; i < stroke_count; ++i) {
                steps[step_count++] = (jetkvm_hidrpc_macro_step_t) {
                    .modifier = strokes[i].modifier,
                    .keys = { strokes[i].key },
                    .delay_ms = MCP_TYPE_DELAY_MS,
                };
                steps[step_count++] = (jetkvm_hidrpc_macro_step_t) {
                    .delay_ms = MCP_TYPE_DELAY_MS,
                };
            }
        }
        if (pass == 0) {
            char shown[200];
            char action[220];
            jetkvm_api_action_text(text, shown, sizeof(shown));
            snprintf(action, sizeof(action), "Typed “%s”", shown);
            activity(run, action);
        } else if (step_count > 0 && !run_keys(run, steps, step_count)) {
            return false;
        }
    }
    return after_action_with(run, &opts, "Typed %u character(s) with the %s.",
                             (unsigned)characters, layout_name);
}

static bool key_steps(tool_run_t *run, const char *combination,
                      jetkvm_hidrpc_macro_step_t steps[2])
{
    char reason[160];
    steps[0] = (jetkvm_hidrpc_macro_step_t) { .delay_ms = MCP_TYPE_DELAY_MS };
    steps[1] = (jetkvm_hidrpc_macro_step_t) { .delay_ms = MCP_KEY_DELAY_MS };
    if (!jetkvm_api_key_combination(combination,
                                    jetkvm_control_keyboard_key_usage,
                                    &steps[0].modifier, steps[0].keys, reason,
                                    sizeof(reason))) {
        return fail(run, "%s", reason);
    }
    return true;
}

static bool tool_press_key(tool_run_t *run)
{
    const char *combination = arg_text(run, "keys", "");
    jetkvm_hidrpc_macro_step_t pair[2];
    if (!key_steps(run, combination, pair)) {
        return false;
    }
    int repeat = 1;
    if (!arg_number_or(run, "repeat", 1, &repeat) || repeat < 1 ||
        repeat > MCP_MAX_KEY_REPEAT) {
        return fail(run, "repeat must be 1 to %d", MCP_MAX_KEY_REPEAT);
    }
    action_screenshot_opts_t opts;
    if (!parse_action_screenshot_opts(run, &opts)) {
        return false;
    }
    char shown[96];
    char action[128];
    jetkvm_api_action_text(combination, shown, sizeof(shown));
    if (repeat > 1) {
        snprintf(action, sizeof(action), "Pressed %s %d times", shown, repeat);
    } else {
        snprintf(action, sizeof(action), "Pressed %s", shown);
    }
    activity(run, action);
    jetkvm_hidrpc_macro_step_t steps[2 * MCP_MAX_KEY_REPEAT];
    for (int i = 0; i < repeat; ++i) {
        steps[2 * i] = pair[0];
        steps[2 * i + 1] = pair[1];
    }
    if (!run_keys(run, steps, 2U * (size_t)repeat)) {
        return false;
    }
    return after_action_with(run, &opts, "Pressed %s %d time(s).", shown,
                             repeat);
}

static bool clipboard_fail(tool_run_t *run, const char *error,
                           const char *instead)
{
    if (strcmp(error, "no OS Services clipboard is connected") == 0) {
        return fail(run, "the clipboard needs OS Services on the connected "
                         "computer, and it is not connected. %s", instead);
    }
    if (strstr(error, "clipboard sharing is turned off") == error) {
        return fail(run, "clipboard sharing is turned off in the OS Services "
                         "settings of the JetKVM. %s", instead);
    }
    return fail(run, "%s. %s", error, instead);
}

static bool tool_copy_text(tool_run_t *run)
{
    static const char instead[] = "Read the text from a screenshot.";
    cJSON *clipboard = NULL;
    char error[200];
    if (!call_method(run, "guestClipboardGet", NULL, false, &clipboard, error,
                     sizeof(error))) {
        return clipboard_fail(run, error, instead);
    }
    activity(run, "Read the clipboard");
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(clipboard, "status");
    const cJSON *text = cJSON_GetObjectItemCaseSensitive(clipboard, "text");
    const char *state = cJSON_IsString(status) ? status->valuestring : "failed";
    if (strcmp(state, "ok") == 0 && cJSON_IsString(text)) {
        run->result->long_text = text->valuestring;
        run->result->long_text_json = clipboard;
        if (cJSON_IsTrue(
                cJSON_GetObjectItemCaseSensitive(clipboard, "truncated"))) {
            run->result->note = "The clipboard has more text than one call "
                                "returns. This is the first part.";
        }
        return true;
    }
    bool empty = strcmp(state, "empty") == 0;
    if (!empty) {
        fail(run, "the connected computer did not give its clipboard (%s). %s",
             state, instead);
    }
    cJSON_Delete(clipboard);
    return empty && done(run, "The clipboard has no text. Select the text "
                              "and press the copy shortcut, then call "
                              "copy_text again.");
}

static bool tool_paste_text(tool_run_t *run)
{
    static const char instead[] = "Use type_text.";
    const char *text = arg_text(run, "text", "");
    if (text[0] == '\0') {
        return fail(run, "text must not be empty");
    }
    action_screenshot_opts_t opts;
    if (!parse_action_screenshot_opts(run, &opts)) {
        return false;
    }
    cJSON *params = cJSON_CreateObject();
    if (!params || !cJSON_AddStringToObject(params, "text", text)) {
        cJSON_Delete(params);
        return fail(run, "the JetKVM has no memory free for this text");
    }
    cJSON *clipboard = NULL;
    char error[200];
    if (!call_method(run, "guestClipboardSet", params, false, &clipboard,
                     error, sizeof(error))) {
        return clipboard_fail(run, error, instead);
    }
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(clipboard, "status");
    bool taken = cJSON_IsString(status) &&
                 strcmp(status->valuestring, "ok") == 0;
    if (!taken) {
        fail(run, "the connected computer did not take the clipboard text "
                  "(%s). %s",
             cJSON_IsString(status) ? status->valuestring : "failed", instead);
    }
    cJSON_Delete(clipboard);
    if (!taken) {
        return false;
    }
    char shown[200];
    char action[220];
    jetkvm_api_action_text(text, shown, sizeof(shown));
    snprintf(action, sizeof(action), "Pasted “%s”", shown);
    activity(run, action);

    const char *keys = NULL;
    cJSON *video = NULL;
    if (call_method(run, "getVideoState", NULL, false, &video, error,
                    sizeof(error))) {
        const cJSON *guest =
            cJSON_GetObjectItemCaseSensitive(video, "guestClipboard");
        const cJSON *os = cJSON_GetObjectItemCaseSensitive(guest, "os");
        const char *name = cJSON_IsString(os) ? os->valuestring : "unknown";
        if (strcmp(name, "macos") == 0) {
            keys = "meta+v";
        } else if (cJSON_IsTrue(
                       cJSON_GetObjectItemCaseSensitive(guest, "primary"))) {
            keys = "shift+insert";
        } else if (strcmp(name, "unknown") != 0) {
            keys = "ctrl+v";
        }
        cJSON_Delete(video);
    }
    if (!keys) {
        return done(run, "The text is on the clipboard. Press the paste "
                         "shortcut of the connected computer with press_key.");
    }
    jetkvm_hidrpc_macro_step_t steps[2];
    if (!key_steps(run, keys, steps)) {
        return false;
    }
    if (!run_keys(run, steps, 2)) {
        char reason[sizeof(run->result->text)];
        snprintf(reason, sizeof(reason), "%s", run->result->text);
        return fail(run, "%.300s The text is on the clipboard of the "
                         "connected computer, and %s was not pressed",
                    reason, keys);
    }
    return after_action_with(
        run, &opts,
        "Pasted %u character(s) with %s. If the text is not in the "
        "screenshot, the program has a different paste shortcut, for example "
        "ctrl+shift+v in a terminal. The text is still on the clipboard.",
        (unsigned)utf8_characters(text), keys);
}

static bool tool_power(tool_run_t *run)
{
    if (strcmp(arg_text(run, "action", ""), "wake") != 0) {
        return fail(run, "action must be wake. The JetKVM Mini has no power "
                         "control extension");
    }
    cJSON *result = NULL;
    char error[200];
    if (!call_method(run, "wakeHost", NULL, true, &result, error,
                     sizeof(error))) {
        return fail(run, "%s", error);
    }
    cJSON_Delete(result);
    activity(run, "Sent a wake signal");
    return after_action(run, "Did the power action wake.");
}

static bool tool_mount_image(tool_run_t *run)
{
    const char *url = arg_text(run, "url", "");
    if (url[0] == '\0') {
        return fail(run, "url must not be empty");
    }
    const char *mode = arg_text(run, "mode", "cdrom");
    if (strcmp(mode, "cdrom") == 0) {
        mode = "CDROM";
    } else if (strcmp(mode, "disk") == 0) {
        mode = "Disk";
    } else {
        return fail(run, "mode must be cdrom or disk");
    }
    cJSON *params = cJSON_CreateObject();
    if (!params || !cJSON_AddStringToObject(params, "url", url) ||
        !cJSON_AddStringToObject(params, "mode", mode)) {
        cJSON_Delete(params);
        return fail(run, "the JetKVM has no memory free for this call");
    }
    cJSON *result = NULL;
    char error[200];
    if (!call_method(run, "mountWithHTTP", params, true, &result, error,
                     sizeof(error))) {
        return fail(run, "%s", error);
    }
    cJSON_Delete(result);
    return done(run, "Mounted %.400s as %s.", url, mode);
}

static bool tool_unmount_image(tool_run_t *run)
{
    cJSON *result = NULL;
    char error[200];
    if (!call_method(run, "unmountImage", NULL, true, &result, error,
                     sizeof(error))) {
        return fail(run, "%s", error);
    }
    cJSON_Delete(result);
    return done(run, "Removed the virtual disk.");
}

static bool tool_terminal(tool_run_t *run)
{
    char *text = NULL;
    if (!api_terminal_call(run->call, arg_text(run, "input", ""), &text,
                           run->result->text, sizeof(run->result->text))) {
        return false;
    }
    run->result->long_text = text;
    run->result->long_text_heap = text;
    return true;
}

static bool tool_screenshot(tool_run_t *run)
{
    const cJSON *size_item = cJSON_GetObjectItemCaseSensitive(run->args, "size");
    bool full_size = false;
    if (size_item != NULL) {
        if (!cJSON_IsString(size_item) ||
            strcmp(size_item->valuestring, "full") != 0) {
            return fail(run, "size must be full, or left out");
        }
        full_size = true;
    }
    const cJSON *quality_item =
        cJSON_GetObjectItemCaseSensitive(run->args, "quality");
    uint8_t quality = 0U;
    if (quality_item != NULL) {
        if (!cJSON_IsNumber(quality_item) ||
            !(quality_item->valuedouble >= 1.0 &&
              quality_item->valuedouble <= 100.0) ||
            (double)(int)quality_item->valuedouble !=
                quality_item->valuedouble) {
            return fail(run, "quality must be an integer from 1 to 100");
        }
        quality = (uint8_t)(int)quality_item->valuedouble;
    }
    jetkvm_video_screenshot_request_t whole = {
        .jpeg_quality = quality,
    };
    if (full_size) {
        whole.max_width = JETKVM_VIDEO_SCREENSHOT_FULL_MAX_WIDTH;
        whole.max_height = JETKVM_VIDEO_SCREENSHOT_FULL_MAX_HEIGHT;
    }
    const char *reason = api_screenshot(&whole, &run->result->screenshot);
    if (reason) {
        return fail(run, "%s", reason);
    }
    activity(run, "Took a screenshot");
    add_screen_elements(run);
    const jetkvm_video_screenshot_t *shot = &run->result->screenshot;
    if (full_size && shot->jpeg_width > 0U && shot->jpeg_height > 0U &&
        (shot->jpeg_width != shot->width ||
         shot->jpeg_height != shot->height)) {
        const double scale_x =
            (double)shot->width / (double)shot->jpeg_width;
        const double scale_y =
            (double)shot->height / (double)shot->jpeg_height;
        return done(run,
                    "The screen is %ux%u and this image is %ux%u, for reading "
                    "only. click, move_mouse, drag, scroll and zoom take "
                    "pixels of the %ux%u default screenshot: multiply x by "
                    "%.3f and y by %.3f (default width / image width, default "
                    "height / image height) before you use a point from this "
                    "image.",
                    (unsigned)shot->source_width, (unsigned)shot->source_height,
                    (unsigned)shot->jpeg_width, (unsigned)shot->jpeg_height,
                    (unsigned)shot->width, (unsigned)shot->height,
                    scale_x, scale_y);
    }
    return done(run, "The screen is %ux%u and this image is %ux%u. Give "
                     "coordinates as pixels in this image.",
                (unsigned)shot->source_width, (unsigned)shot->source_height,
                (unsigned)shot->width, (unsigned)shot->height);
}

static bool tool_zoom(tool_run_t *run)
{
    jetkvm_api_screen_t screen;
    jetkvm_api_region_t view;
    jetkvm_api_region_t source;
    if (!screen_view(run, &screen) || !arg_number(run, "x", &view.x) ||
        !arg_number(run, "y", &view.y) ||
        !arg_number(run, "width", &view.width) ||
        !arg_number(run, "height", &view.height)) {
        return false;
    }
    if (!jetkvm_api_screen_region(&screen, &view, &source)) {
        return fail(run, "the region must be inside the %dx%d screenshot",
                    screen.view_width, screen.view_height);
    }
    const jetkvm_video_screenshot_request_t region = {
        .crop_x = (uint16_t)source.x,
        .crop_y = (uint16_t)source.y,
        .crop_width = (uint16_t)source.width,
        .crop_height = (uint16_t)source.height,
    };
    jetkvm_video_screenshot_t *shot = &run->result->screenshot;
    const char *reason = api_screenshot(&region, shot);
    if (reason) {
        return fail(run, "%s", reason);
    }
    if (shot->source_width != screen.source_width ||
        shot->source_height != screen.source_height) {
        jetkvm_video_screenshot_free(shot);
        return fail(run, "the screen changed its size. Take a new screenshot");
    }
    activity(run, "Took a screenshot");
    /* The image shows more than the region when the region is small or at
     * an edge, and the elements are those of the image. */
    jetkvm_api_region_t shown;
    jetkvm_api_screen_view_area(&screen, &source, &shown);
    const uint16_t area[4] = {
        (uint16_t)shown.x, (uint16_t)shown.y,
        (uint16_t)shown.width, (uint16_t)shown.height,
    };
    add_elements(run, screen.view_width, screen.view_height, area);
    return done(run, "The region %d,%d %dx%d in more detail. Do not take "
                     "coordinates from this image.",
                view.x, view.y, view.width, view.height);
}

static bool tool_wait_for_screen(tool_run_t *run)
{
    jetkvm_api_wait_mode_t mode = JETKVM_API_WAIT_CHANGE;
    const cJSON *mode_item = cJSON_GetObjectItemCaseSensitive(run->args, "mode");
    if (mode_item != NULL) {
        if (!cJSON_IsString(mode_item) || mode_item->valuestring[0] == '\0' ||
            !jetkvm_api_wait_mode_parse(mode_item->valuestring, false, &mode)) {
            return fail(run, "mode must be change or stable");
        }
    }
    uint32_t timeout_ms = JETKVM_API_WAIT_TIMEOUT_DEFAULT_MS;
    uint32_t stable_ms = JETKVM_API_WAIT_STABLE_DEFAULT_MS;
    if (!arg_uint_range_or(run, "timeout_ms", 0U, JETKVM_API_WAIT_TIMEOUT_MAX_MS,
                           JETKVM_API_WAIT_TIMEOUT_DEFAULT_MS, &timeout_ms) ||
        !arg_uint_range_or(run, "stable_ms", 0U, JETKVM_API_WAIT_TIMEOUT_MAX_MS,
                           JETKVM_API_WAIT_STABLE_DEFAULT_MS, &stable_ms)) {
        return false;
    }
    uint16_t threshold_permille = JETKVM_API_WAIT_THRESHOLD_DEFAULT_PERMILLE;
    const cJSON *threshold_item =
        cJSON_GetObjectItemCaseSensitive(run->args, "threshold");
    if (threshold_item != NULL) {
        if (!cJSON_IsNumber(threshold_item) ||
            !jetkvm_api_threshold_from_double(threshold_item->valuedouble,
                                              &threshold_permille)) {
            return fail(run, "threshold must be a number from 0 to 100");
        }
    }
    const cJSON *size_item = cJSON_GetObjectItemCaseSensitive(run->args, "size");
    bool full_size = false;
    if (size_item != NULL) {
        if (!cJSON_IsString(size_item) ||
            strcmp(size_item->valuestring, "full") != 0) {
            return fail(run, "size must be full, or left out");
        }
        full_size = true;
    }
    uint32_t quality = 0U;
    if (cJSON_GetObjectItemCaseSensitive(run->args, "quality") != NULL &&
        !arg_uint_range_or(run, "quality", 1U, 100U, 0U, &quality)) {
        return false;
    }
    bool has_region = false;
    jetkvm_api_screen_t screen = { 0 };
    jetkvm_api_region_t view = { 0 };
    jetkvm_api_region_t source = { 0 };
    const cJSON *region_item =
        cJSON_GetObjectItemCaseSensitive(run->args, "region");
    if (region_item != NULL) {
        if (!cJSON_IsString(region_item) ||
            !jetkvm_api_region_parse(region_item->valuestring, &view)) {
            return fail(run, "region must be x,y,width,height");
        }
        if (!screen_view(run, &screen)) {
            return false;
        }
        if (!jetkvm_api_screen_region(&screen, &view, &source)) {
            return fail(run, "the region must be inside the %dx%d screenshot",
                        screen.view_width, screen.view_height);
        }
        has_region = true;
    }
    api_wait_options_t options = {
        .mode = mode,
        .timeout_ms = timeout_ms,
        .stable_ms = stable_ms,
        .threshold_permille = threshold_permille,
        .shot = {
            .jpeg_quality = (uint8_t)quality,
        },
    };
    if (full_size) {
        options.shot.max_width = JETKVM_VIDEO_SCREENSHOT_FULL_MAX_WIDTH;
        options.shot.max_height = JETKVM_VIDEO_SCREENSHOT_FULL_MAX_HEIGHT;
    }
    if (has_region) {
        options.shot.crop_x = (uint16_t)source.x;
        options.shot.crop_y = (uint16_t)source.y;
        options.shot.crop_width = (uint16_t)source.width;
        options.shot.crop_height = (uint16_t)source.height;
    }
    uint32_t elapsed_ms = 0U;
    jetkvm_api_error_t auth_error = { 0 };
    const char *reason = NULL;
    jetkvm_video_screenshot_t *shot = &run->result->screenshot;
    const api_wait_outcome_t outcome = api_wait_for_screen(
        run->call, &options, shot, &elapsed_ms, &auth_error, &reason);
    if (outcome == API_WAIT_AUTH_ERROR) {
        return fail(run, "%s", auth_error.message);
    }
    if (outcome == API_WAIT_SCREENSHOT_ERROR) {
        return fail(run, "%s",
                    reason ? reason :
                             "the JetKVM could not make the screenshot");
    }
    if (outcome == API_WAIT_TIMEOUT) {
        return done(run, "{\"changed\":false,\"timed_out\":true}");
    }
    if (has_region &&
        (shot->source_width != screen.source_width ||
         shot->source_height != screen.source_height)) {
        jetkvm_video_screenshot_free(shot);
        return fail(run, "the screen changed its size. Take a new screenshot");
    }
    activity(run, "Took a screenshot");
    const char *event = mode == JETKVM_API_WAIT_STABLE ? "stabilized" :
                                                         "changed";
    if (has_region) {
        jetkvm_api_region_t shown;
        jetkvm_api_screen_view_area(&screen, &source, &shown);
        const uint16_t area[4] = {
            (uint16_t)shown.x, (uint16_t)shown.y,
            (uint16_t)shown.width, (uint16_t)shown.height,
        };
        add_elements(run, screen.view_width, screen.view_height, area);
        return done(run,
                    "Screen %s after %u ms. The region %d,%d %dx%d is %ux%u "
                    "(screen %ux%u). Do not take coordinates from this image.",
                    event, (unsigned)elapsed_ms, view.x, view.y, view.width,
                    view.height, (unsigned)shot->jpeg_width,
                    (unsigned)shot->jpeg_height, (unsigned)shot->source_width,
                    (unsigned)shot->source_height);
    }
    add_screen_elements(run);
    if (full_size &&
        (shot->jpeg_width != shot->width ||
         shot->jpeg_height != shot->height)) {
        return done(run,
                    "Screen %s after %u ms. The screen is %ux%u and this "
                    "image is %ux%u. Give coordinates for click, move_mouse, "
                    "drag, scroll and zoom as pixels in the %ux%u default "
                    "screenshot.",
                    event, (unsigned)elapsed_ms, (unsigned)shot->source_width,
                    (unsigned)shot->source_height, (unsigned)shot->jpeg_width,
                    (unsigned)shot->jpeg_height, (unsigned)shot->width,
                    (unsigned)shot->height);
    }
    return done(run,
                "Screen %s after %u ms. The screen is %ux%u and this image is "
                "%ux%u. Give coordinates as pixels in this image.",
                event, (unsigned)elapsed_ms, (unsigned)shot->source_width,
                (unsigned)shot->source_height, (unsigned)shot->width,
                (unsigned)shot->height);
}

static bool tool_run_actions(tool_run_t *run)
{
    api_actions_outcome_t outcome = { .keep_screenshot = true };
    if (!api_run_actions(run->call, run->args, &outcome)) {
        jetkvm_video_screenshot_free(&outcome.screenshot);
        cJSON_Delete(outcome.result);
        fail(run, "%s", outcome.error.message);
        if (outcome.error_data != NULL) {
            char *details = cJSON_PrintUnformatted(outcome.error_data);
            cJSON_Delete(outcome.error_data);
            if (details != NULL) {
                const size_t msg_len = strlen(outcome.error.message);
                const size_t det_len = strlen(details);
                char *combined = cJSON_malloc(msg_len + det_len + 2U);
                if (combined != NULL) {
                    memcpy(combined, outcome.error.message, msg_len);
                    combined[msg_len] = ' ';
                    memcpy(combined + msg_len + 1U, details, det_len + 1U);
                    cJSON_free(details);
                    run->result->long_text = combined;
                    run->result->long_text_heap = combined;
                    run->result->keep_long_text_on_error = true;
                    return false;
                }
                cJSON_free(details);
            }
        }
        return false;
    }
    char *encoded = cJSON_PrintUnformatted(outcome.result);
    cJSON_Delete(outcome.result);
    cJSON_Delete(outcome.error_data);
    if (encoded == NULL) {
        jetkvm_video_screenshot_free(&outcome.screenshot);
        return fail(run, "the JetKVM has no memory free for this result");
    }
    run->result->long_text = encoded;
    run->result->long_text_heap = encoded;
    if (outcome.screenshot.jpeg != NULL) {
        run->result->screenshot = outcome.screenshot;
        if (outcome.screenshot_is_region) {
            jetkvm_api_region_t shown;
            jetkvm_api_screen_view_area(&outcome.screenshot_screen,
                                        &outcome.screenshot_source, &shown);
            const uint16_t area[4] = {
                (uint16_t)shown.x, (uint16_t)shown.y,
                (uint16_t)shown.width, (uint16_t)shown.height,
            };
            add_elements(run, outcome.screenshot_screen.view_width,
                         outcome.screenshot_screen.view_height, area);
        } else {
            add_screen_elements(run);
        }
    }
    return true;
}

static int compare_names(const void *left, const void *right)
{
    return strcmp(*(const char *const *)left, *(const char *const *)right);
}

static bool tool_list_methods(tool_run_t *run)
{
    size_t total = 0;
    while (jetkvm_control_rpc_method_name(total)) {
        ++total;
    }
    const char **names =
        jetkvm_memory_policy_control_alloc((total + 1U) * sizeof(*names));
    if (!names) {
        return fail(run, "the JetKVM has no memory free for this call");
    }
    size_t count = 0;
    size_t size = 1;
    for (size_t i = 0; i < total; ++i) {
        const char *name = jetkvm_control_rpc_method_name(i);
        if (jetkvm_api_role_allows(run->call->identity.role,
                                   jetkvm_api_method_role(name))) {
            names[count++] = name;
            size += strlen(name) + 1U;
        }
    }
    qsort(names, count, sizeof(*names), compare_names);
    char *list = cJSON_malloc(size);
    if (!list) {
        jetkvm_memory_policy_control_free(names);
        return fail(run, "the JetKVM has no memory free for this call");
    }
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        used += (size_t)snprintf(list + used, size - used, "%s\n", names[i]);
    }
    list[used] = '\0';
    jetkvm_memory_policy_control_free(names);
    run->result->long_text = list;
    run->result->long_text_heap = list;
    return true;
}

static bool tool_call_method(tool_run_t *run)
{
    const char *method = arg_text(run, "method", "");
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(run->args, "params");
    cJSON *copy = cJSON_IsObject(params) ? cJSON_Duplicate(params, true) : NULL;
    if (cJSON_IsObject(params) && !copy) {
        return fail(run, "the JetKVM has no memory free for this call");
    }
    cJSON *result = NULL;
    char error[sizeof(run->result->text)];
    if (!call_method(run, method, copy, true, &result, error, sizeof(error))) {
        return fail(run, "%s", error);
    }
    /* cJSON prints with the allocator of the control heap. */
    char *encoded = cJSON_PrintUnformatted(result);
    cJSON_Delete(result);
    if (!encoded) {
        return fail(run, "the JetKVM has no memory free for this result");
    }
    run->result->long_text = encoded;
    run->result->long_text_heap = encoded;
    return true;
}

typedef struct {
    const char *name;
    const char *type;
    const char *description;
    const char *const *values;
    bool required;
} tool_property_t;

typedef struct {
    const char *name;
    const char *description;
    jetkvm_api_role_t role;
    bool input;
    tool_fn run;
    tool_property_t properties[8];
} tool_t;

#define X_PROPERTY { "x", "integer", "X in screenshot pixels.", NULL, true }
#define Y_PROPERTY { "y", "integer", "Y in screenshot pixels.", NULL, true }
#define ACTION_SCREENSHOT_PROPERTIES                                         \
    { "screenshot", "boolean",                                               \
      "Include a screenshot after the action. Default: true.", NULL, false }, \
    { "wait", "string",                                                      \
      "Screen wait after the action: none, change, or stable. Leave out "    \
      "for the default short settle.",                                       \
      ACTION_WAIT_MODES, false },                                            \
    { "timeout_ms", "integer",                                               \
      "Wait timeout in ms (0 to 30000). Default: 5000.", NULL, false },      \
    { "stable_ms", "integer",                                                \
      "Quiet time for wait=\"stable\" in ms (0 to 30000). Default: 300.",    \
      NULL, false }

static const char *const SCREENSHOT_SIZES[] = { "full", NULL };
static const char *const COORD_SPACES[] = { "default", "full", NULL };
static const char *const WAIT_MODES[] = { "change", "stable", NULL };
static const char *const ACTION_WAIT_MODES[] = {
    "none", "change", "stable", NULL,
};
static const char *const BUTTONS[] = { "left", "right", "middle", NULL };
static const char *const DIRECTIONS[] = { "up", "down", "left", "right", NULL };
static const char *const POWER_ACTIONS[] = { "wake", NULL };
static const char *const MEDIA_MODES[] = { "cdrom", "disk", NULL };

static const tool_t TOOLS[] = {
    {
        .name = "screenshot", .role = JETKVM_API_ROLE_VIEW,
        .run = tool_screenshot,
        .description = "Take a screenshot of the connected computer. "
            "Coordinates for all other tools are pixels in this image.",
        .properties = {
            { "size", "string",
              "Image size. Leave out for the default screenshot (up to "
              "1280x720). Use \"full\" for full resolution (up to 1920x1920).",
              SCREENSHOT_SIZES, false },
            { "quality", "integer",
              "JPEG quality from 1 to 100. Default: 80.", NULL, false },
        },
    },
    {
        .name = "wait_for_screen", .role = JETKVM_API_ROLE_VIEW,
        .run = tool_wait_for_screen,
        .description = "Wait for the screen (or a region) to change or "
            "stabilize, then return a screenshot. Returns "
            "{\"changed\":false,\"timed_out\":true} without an image on "
            "timeout.",
        .properties = {
            { "mode", "string",
              "change: return when the screen changes; stable: return once "
              "it stays unchanged for stable_ms. Default: change.",
              WAIT_MODES, false },
            { "timeout_ms", "integer",
              "Maximum wait time in ms (0 to 30000). Default: 5000.", NULL,
              false },
            { "stable_ms", "integer",
              "Required quiet time for mode=\"stable\" in ms (0 to 30000). "
              "Default: 300.", NULL, false },
            { "threshold", "number",
              "Minimum percentage of screen cells that must differ (0 to "
              "100). Default: 1.", NULL, false },
            { "region", "string",
              "Region as \"x,y,width,height\" in default screenshot pixels.",
              NULL, false },
            { "size", "string",
              "Image size. Leave out for default (up to 1280x720). Use "
              "\"full\" for full resolution (up to 1920x1920).",
              SCREENSHOT_SIZES, false },
            { "quality", "integer",
              "JPEG quality from 1 to 100. Default: 80.", NULL, false },
        },
    },
    {
        .name = "zoom", .role = JETKVM_API_ROLE_VIEW, .run = tool_zoom,
        .description = "Get a region of the screen in more detail, to read "
            "small text. x and y are the top left corner of the region. A "
            "smaller region gives more detail.",
        .properties = {
            X_PROPERTY, Y_PROPERTY,
            { "width", "integer", "Width of the region in screenshot pixels.",
              NULL, true },
            { "height", "integer",
              "Height of the region in screenshot pixels.", NULL, true },
        },
    },
    {
        .name = "click", .role = JETKVM_API_ROLE_CONTROL, .input = true,
        .run = tool_click,
        .description = "Click at a point. Returns a new screenshot.",
        .properties = {
            X_PROPERTY, Y_PROPERTY,
            { "button", "string", "Mouse button. Default: left.", BUTTONS,
              false },
            { "count", "integer",
              "Number of clicks: 2 for a double click. Default: 1.", NULL,
              false },
            ACTION_SCREENSHOT_PROPERTIES,
        },
    },
    {
        .name = "move_mouse", .role = JETKVM_API_ROLE_CONTROL, .input = true,
        .run = tool_move,
        .description = "Move the pointer to a point without a click, for "
            "example to show a tooltip. Returns a new screenshot.",
        .properties = {
            X_PROPERTY, Y_PROPERTY,
            ACTION_SCREENSHOT_PROPERTIES,
        },
    },
    {
        .name = "drag", .role = JETKVM_API_ROLE_CONTROL, .input = true,
        .run = tool_drag,
        .description = "Press the left button at one point, move to a second "
            "point, and release. Returns a new screenshot.",
        .properties = {
            { "from_x", "integer", "Start X in screenshot pixels.", NULL,
              true },
            { "from_y", "integer", "Start Y in screenshot pixels.", NULL,
              true },
            { "to_x", "integer", "End X in screenshot pixels.", NULL, true },
            { "to_y", "integer", "End Y in screenshot pixels.", NULL, true },
            ACTION_SCREENSHOT_PROPERTIES,
        },
    },
    {
        .name = "scroll", .role = JETKVM_API_ROLE_CONTROL, .input = true,
        .run = tool_scroll,
        .description = "Turn the mouse wheel with the pointer at a point. "
            "Returns a new screenshot. A computer with natural scrolling, "
            "which is the default on macOS, moves the content the opposite "
            "way. If the content moved the wrong way or did not move, use "
            "the opposite direction.",
        .properties = {
            X_PROPERTY, Y_PROPERTY,
            { "direction", "string", "Scroll direction.", DIRECTIONS, true },
            { "amount", "integer", "Wheel steps. Default: 3.", NULL, false },
            ACTION_SCREENSHOT_PROPERTIES,
        },
    },
    {
        .name = "type_text", .role = JETKVM_API_ROLE_CONTROL, .input = true,
        .run = tool_type_text,
        .description = "Type text on the keyboard at the current focus, 2000 "
            "characters at most. Use a newline for Enter. For shortcuts and "
            "special keys, use press_key. A program with autocorrect can "
            "change the typed text; paste_text puts in exact text. Returns a "
            "new screenshot.",
        .properties = {
            { "text", "string", "The text to type.", NULL, true },
            ACTION_SCREENSHOT_PROPERTIES,
        },
    },
    {
        .name = "paste_text", .role = JETKVM_API_ROLE_CONTROL, .input = true,
        .run = tool_paste_text,
        .description = "Paste text at the current focus through the "
            "clipboard: exact, fast, and independent of the keyboard layout. "
            "Needs OS Services on the connected computer; without it, the "
            "call returns an error and you use type_text. Replaces the "
            "clipboard content. Returns a new screenshot.",
        .properties = {
            { "text", "string", "The text to paste.", NULL, true },
            ACTION_SCREENSHOT_PROPERTIES,
        },
    },
    {
        .name = "copy_text", .role = JETKVM_API_ROLE_CONTROL,
        .run = tool_copy_text,
        .description = "Get the clipboard text of the connected computer as "
            "exact characters. First select the text and press the copy "
            "shortcut with press_key (ctrl+c, on macOS meta+c). Needs OS "
            "Services on the connected computer; without it, the call "
            "returns an error and you read the text from a screenshot.",
    },
    {
        .name = "press_key", .role = JETKVM_API_ROLE_CONTROL, .input = true,
        .run = tool_press_key,
        .description = "Press one key or one key combination, for example "
            "enter, esc, tab, f5, ctrl+c, alt+f4, ctrl+alt+delete, "
            "cmd+space. Returns a new screenshot.",
        .properties = {
            { "keys", "string",
              "Key names joined with +. Modifiers: ctrl, shift, alt, altgr, "
              "meta. cmd and win are other names for meta.", NULL, true },
            { "repeat", "integer", "Number of presses. Default: 1.", NULL,
              false },
            ACTION_SCREENSHOT_PROPERTIES,
        },
    },
    {
        .name = "run_actions", .role = JETKVM_API_ROLE_CONTROL, .input = true,
        .run = tool_run_actions,
        .description = "Run a batch of up to 32 input, wait, and screenshot "
            "steps in one call (type_text, press_key, key_down, key_up, "
            "click, move_mouse, scroll, wait_ms, wait_for_screen, "
            "screenshot). Validates all steps upfront and always releases "
            "held keys and mouse buttons on exit. Returns the JPEG from "
            "the last screenshot step; later steps do not replace it. "
            "With no screenshot step, returns the last wait_for_screen "
            "JPEG.",
        .properties = {
            { "actions", "array",
              "Ordered array of 1 to 32 action objects, each with a \"type\" "
              "field.", NULL, true },
            { "coordinate_space", "string",
              "Coordinate space for mouse/scroll steps: \"default\" (default "
              "screenshot pixels) or \"full\" (full source screen pixels). "
              "Default: default.", COORD_SPACES, false },
            { "image_width", "integer",
              "Reference image width (1 to 7680) for mouse/scroll "
              "coordinates; must be paired with image_height.", NULL, false },
            { "image_height", "integer",
              "Reference image height (1 to 7680) for mouse/scroll "
              "coordinates; must be paired with image_width.", NULL, false },
        },
    },
    {
        .name = "power", .role = JETKVM_API_ROLE_CONTROL, .run = tool_power,
        .description = "Wake the connected computer from sleep through USB. "
            "Returns a new screenshot.",
        .properties = {
            { "action", "string", "wake: wake from sleep through USB.",
              POWER_ACTIONS, true },
        },
    },
    {
        .name = "mount_image", .role = JETKVM_API_ROLE_CONTROL,
        .run = tool_mount_image,
        .description = "Connect a disk image from an HTTP URL to the "
            "computer as a virtual USB drive.",
        .properties = {
            { "url", "string", "HTTP or HTTPS URL of an ISO or disk image.",
              NULL, true },
            { "mode", "string",
              "cdrom for an ISO image, disk for a raw disk image. Default: "
              "cdrom.", MEDIA_MODES, false },
        },
    },
    {
        .name = "unmount_image", .role = JETKVM_API_ROLE_CONTROL,
        .run = tool_unmount_image,
        .description = "Remove the virtual USB drive from the computer.",
    },
    {
        .name = "terminal", .role = JETKVM_API_ROLE_CONTROL,
        .run = tool_terminal,
        .description = "Run commands in a shell on the connected computer, "
            "as text, without the screen. Needs OS Services on the connected "
            "computer, with the terminal turned on; without it, the call "
            "returns an error and you use the screenshot, type_text and "
            "press_key tools. The call sends the input, then returns the "
            "output that arrives until the output stops for a moment, 5 "
            "seconds at most. Call without input to read more output of a "
            "long command. The session stays open between calls, and closes "
            "after 10 minutes without a call.",
        .properties = {
            { "input", "string",
              "Text to send. Write \\n for Enter. Control characters work, "
              "for example \\u0003 for ctrl+c. Leave it out to read new "
              "output only.", NULL, false },
        },
    },
    {
        .name = "list_methods", .role = JETKVM_API_ROLE_ADMIN,
        .run = tool_list_methods,
        .description = "List the JSON-RPC methods of the JetKVM that "
            "call_method can use.",
    },
    {
        .name = "call_method", .role = JETKVM_API_ROLE_ADMIN,
        .run = tool_call_method,
        .description = "Call a JSON-RPC method of the JetKVM, to read or "
            "change its settings.",
        .properties = {
            { "method", "string", "Method name from list_methods.", NULL,
              true },
            { "params", "object", "Parameters by name.", NULL, false },
        },
    },
};

#define TOOL_COUNT (sizeof(TOOLS) / sizeof(TOOLS[0]))
#define TOOL_PROPERTY_COUNT \
    (sizeof(TOOLS[0].properties) / sizeof(TOOLS[0].properties[0]))

static bool add_tool(cJSON *tools, const tool_t *tool)
{
    cJSON *entry = cJSON_CreateObject();
    if (!entry || !cJSON_AddItemToArray(tools, entry)) {
        cJSON_Delete(entry);
        return false;
    }
    cJSON *schema = NULL;
    cJSON *properties = NULL;
    cJSON *required = NULL;
    if (!cJSON_AddStringToObject(entry, "name", tool->name) ||
        !cJSON_AddStringToObject(entry, "description", tool->description) ||
        !(schema = cJSON_AddObjectToObject(entry, "inputSchema")) ||
        !cJSON_AddStringToObject(schema, "type", "object") ||
        !(properties = cJSON_AddObjectToObject(schema, "properties"))) {
        return false;
    }
    for (size_t i = 0; i < TOOL_PROPERTY_COUNT && tool->properties[i].name;
         ++i) {
        const tool_property_t *property = &tool->properties[i];
        cJSON *item = cJSON_AddObjectToObject(properties, property->name);
        if (!item || !cJSON_AddStringToObject(item, "type", property->type)) {
            return false;
        }
        if (strcmp(property->type, "array") == 0) {
            cJSON *items = cJSON_AddObjectToObject(item, "items");
            if (!items || !cJSON_AddStringToObject(items, "type", "object")) {
                return false;
            }
        }
        if (property->values) {
            cJSON *values = cJSON_AddArrayToObject(item, "enum");
            for (size_t j = 0; values && property->values[j]; ++j) {
                cJSON *value = cJSON_CreateString(property->values[j]);
                if (!value || !cJSON_AddItemToArray(values, value)) {
                    cJSON_Delete(value);
                    return false;
                }
            }
            if (!values) {
                return false;
            }
        }
        if (!cJSON_AddStringToObject(item, "description",
                                     property->description)) {
            return false;
        }
        if (property->required) {
            if (!required &&
                !(required = cJSON_AddArrayToObject(schema, "required"))) {
                return false;
            }
            cJSON *name = cJSON_CreateString(property->name);
            if (!name || !cJSON_AddItemToArray(required, name)) {
                cJSON_Delete(name);
                return false;
            }
        }
    }
    return true;
}

static cJSON *new_response(const cJSON *id, cJSON **result)
{
    cJSON *response = cJSON_CreateObject();
    cJSON *id_copy = cJSON_Duplicate(id, true);
    if (!response || !id_copy ||
        !cJSON_AddStringToObject(response, "jsonrpc", "2.0") ||
        !cJSON_AddItemToObject(response, "id", id_copy)) {
        cJSON_Delete(id_copy);
        cJSON_Delete(response);
        return NULL;
    }
    if (result && !(*result = cJSON_AddObjectToObject(response, "result"))) {
        cJSON_Delete(response);
        return NULL;
    }
    return response;
}

static void send_protocol_error(api_call_t *call, httpd_req_t *req,
                                const cJSON *id, int code, const char *format,
                                ...)
{
    jetkvm_api_error_t error = { .status = 200, .code = code };
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(error.message, sizeof(error.message), format, arguments);
    va_end(arguments);
    api_send_error(req, id, &error, call);
}

static cJSON *text_content(const char *text)
{
    cJSON *item = cJSON_CreateObject();
    if (!item || !cJSON_AddStringToObject(item, "type", "text") ||
        !cJSON_AddStringToObject(item, "text", text)) {
        cJSON_Delete(item);
        return NULL;
    }
    return item;
}

static bool send_chunk(httpd_req_t *req, const char *text, size_t size)
{
    return size == 0 || httpd_resp_send_chunk(req, text, (ssize_t)size) == ESP_OK;
}

static bool send_text(httpd_req_t *req, const char *text)
{
    return send_chunk(req, text, strlen(text));
}

/* The JPEG as base64 would double the reply in memory, so the response goes
 * out in pieces and the picture is encoded piece by piece. */
static void send_tool_result(api_call_t *call, httpd_req_t *req,
                             const cJSON *id, const tool_result_t *result)
{
    const char *text = result->long_text ? result->long_text : result->text;
    cJSON *first = text_content(text);
    cJSON *second = result->note ? text_content(result->note) : NULL;
    cJSON *third = result->elements ? text_content(result->elements) : NULL;
    char *id_text = cJSON_PrintUnformatted(id);
    char *first_text = first ? cJSON_PrintUnformatted(first) : NULL;
    char *second_text = second ? cJSON_PrintUnformatted(second) : NULL;
    char *third_text = third ? cJSON_PrintUnformatted(third) : NULL;
    char *encoded = result->screenshot.jpeg ?
        jetkvm_memory_policy_control_alloc(MCP_BASE64_INPUT_BYTES / 3U * 4U + 1U) :
        NULL;
    cJSON_Delete(first);
    cJSON_Delete(second);
    cJSON_Delete(third);
    if (!id_text || !first_text || (result->note && !second_text) ||
        (result->elements && !third_text) ||
        (result->screenshot.jpeg && !encoded)) {
        send_protocol_error(call, req, id, -32603, "Internal error");
    } else {
        api_set_json_headers(req, 200);
        bool sent = send_text(req, "{\"jsonrpc\":\"2.0\",\"id\":") &&
            send_text(req, id_text) &&
            send_text(req, ",\"result\":{\"content\":[") &&
            send_text(req, first_text) &&
            (!second_text ||
             (send_text(req, ",") && send_text(req, second_text)));
        if (sent && result->screenshot.jpeg) {
            sent = send_text(req, ",{\"type\":\"image\",\"data\":\"");
            for (size_t offset = 0;
                 sent && offset < result->screenshot.jpeg_size;
                 offset += MCP_BASE64_INPUT_BYTES) {
                size_t size = result->screenshot.jpeg_size - offset;
                if (size > MCP_BASE64_INPUT_BYTES) {
                    size = MCP_BASE64_INPUT_BYTES;
                }
                size_t written = 0;
                sent = mbedtls_base64_encode(
                           (unsigned char *)encoded,
                           MCP_BASE64_INPUT_BYTES / 3U * 4U + 1U, &written,
                           result->screenshot.jpeg + offset, size) == 0 &&
                       send_chunk(req, encoded, written);
            }
            sent = sent && send_text(req, "\",\"mimeType\":\"image/jpeg\"}");
        }
        sent = sent && (!third_text ||
                        (send_text(req, ",") && send_text(req, third_text)));
        sent = sent && send_text(req, result->is_error ?
                                          "],\"isError\":true}}" : "]}}");
        if (sent) {
            (void)httpd_resp_send_chunk(req, NULL, 0);
        } else {
            ESP_LOGW(TAG, "the client left before the end of a tool result");
        }
    }
    jetkvm_memory_policy_control_free(encoded);
    cJSON_free(id_text);
    cJSON_free(first_text);
    cJSON_free(second_text);
    cJSON_free(third_text);
}

static void call_tool(api_call_t *call, httpd_req_t *req, const cJSON *id,
                      const cJSON *params)
{
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(params, "name");
    const cJSON *args = cJSON_GetObjectItemCaseSensitive(params, "arguments");
    if (!cJSON_IsObject(params) || !cJSON_IsString(name) ||
        (args && !cJSON_IsObject(args) && !cJSON_IsNull(args))) {
        send_protocol_error(call, req, id, -32602, "Invalid params");
        return;
    }
    const tool_t *tool = NULL;
    for (size_t i = 0; i < TOOL_COUNT && !tool; ++i) {
        if (strcmp(TOOLS[i].name, name->valuestring) == 0 &&
            jetkvm_api_role_allows(call->identity.role, TOOLS[i].role)) {
            tool = &TOOLS[i];
        }
    }
    if (!tool) {
        send_protocol_error(call, req, id, -32602, "Unknown tool: %.200s",
                            name->valuestring);
        return;
    }
    tool_result_t *result = jetkvm_memory_policy_control_alloc(sizeof(*result));
    if (!result) {
        send_protocol_error(call, req, id, -32603, "Internal error");
        return;
    }
    memset(result, 0, sizeof(*result));
    tool_run_t run = {
        .call = call,
        .args = cJSON_IsObject(args) ? args : NULL,
        .result = result,
    };
    jetkvm_api_error_t refused;
    bool allowed = tool->input ?
        api_input_allowed(call, &refused) :
        jetkvm_api_access_allowed(&call->identity, &refused);
    const int64_t start = esp_timer_get_time();
    if (!allowed) {
        result->is_error = true;
        snprintf(result->text, sizeof(result->text), "%s", refused.message);
    } else if (!tool->run(&run)) {
        result->is_error = true;
        ESP_LOGW(TAG, "tool %s of token %s failed: %s", tool->name,
                 call->identity.name, result->text);
    } else {
        ESP_LOGI(TAG, "tool %s of token %s: %u ms", tool->name,
                 call->identity.name,
                 (unsigned)((esp_timer_get_time() - start) / 1000));
    }
    if (result->is_error) {
        jetkvm_video_screenshot_free(&result->screenshot);
        heap_caps_free(result->elements);
        result->elements = NULL;
        if (!result->keep_long_text_on_error) {
            result->long_text = NULL;
        }
        result->note = NULL;
    }
    send_tool_result(call, req, id, result);
    jetkvm_video_screenshot_free(&result->screenshot);
    heap_caps_free(result->elements);
    cJSON_Delete(result->long_text_json);
    cJSON_free(result->long_text_heap);
    jetkvm_memory_policy_control_free(result);
}

void api_mcp_handle(api_call_t *call, httpd_req_t *req, const char *body,
                    size_t size)
{
    cJSON *request = cJSON_ParseWithLength(body, size);
    const cJSON *method = cJSON_GetObjectItemCaseSensitive(request, "method");
    if (!cJSON_IsObject(request) || !cJSON_IsString(method) ||
        method->valuestring[0] == '\0') {
        jetkvm_api_error_t error = { .status = 400, .code = -32700 };
        snprintf(error.message, sizeof(error.message),
                 "Send one JSON-RPC 2.0 request object with a method.");
        api_send_error(req, NULL, &error, call);
        cJSON_Delete(request);
        return;
    }
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(request, "id");
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(request, "params");
    if (!id || cJSON_IsNull(id)) {
        /* A notification, such as notifications/initialized. */
        httpd_resp_set_status(req, "202 Accepted");
        (void)httpd_resp_send(req, NULL, 0);
        cJSON_Delete(request);
        return;
    }

    cJSON *result = NULL;
    cJSON *response = NULL;
    bool built = false;
    if (strcmp(method->valuestring, "initialize") == 0) {
        const cJSON *asked =
            cJSON_GetObjectItemCaseSensitive(params, "protocolVersion");
        const char *version = MCP_PROTOCOL_VERSIONS[0];
        for (size_t i = 0; cJSON_IsString(asked) &&
                           i < sizeof(MCP_PROTOCOL_VERSIONS) /
                                   sizeof(MCP_PROTOCOL_VERSIONS[0]);
             ++i) {
            if (strcmp(MCP_PROTOCOL_VERSIONS[i], asked->valuestring) == 0) {
                version = MCP_PROTOCOL_VERSIONS[i];
            }
        }
        char app_version[JETKVM_OTA_VERSION_CAPACITY];
        char system_version[JETKVM_OTA_VERSION_CAPACITY];
        jetkvm_ota_local_versions(app_version, sizeof(app_version),
                                  system_version, sizeof(system_version));
        cJSON *capabilities = NULL;
        cJSON *server = NULL;
        response = new_response(id, &result);
        built = response &&
            cJSON_AddStringToObject(result, "protocolVersion", version) &&
            (capabilities = cJSON_AddObjectToObject(result, "capabilities")) &&
            cJSON_AddObjectToObject(capabilities, "tools") &&
            (server = cJSON_AddObjectToObject(result, "serverInfo")) &&
            cJSON_AddStringToObject(server, "name", "jetkvm") &&
            cJSON_AddStringToObject(server, "title", "JetKVM Mini") &&
            cJSON_AddStringToObject(server, "version", app_version) &&
            cJSON_AddStringToObject(result, "instructions", MCP_INSTRUCTIONS);
    } else if (strcmp(method->valuestring, "ping") == 0) {
        response = new_response(id, &result);
        built = response != NULL;
    } else if (strcmp(method->valuestring, "tools/list") == 0) {
        response = new_response(id, &result);
        cJSON *tools = response ? cJSON_AddArrayToObject(result, "tools") : NULL;
        built = tools != NULL;
        for (size_t i = 0; built && i < TOOL_COUNT; ++i) {
            if (jetkvm_api_role_allows(call->identity.role, TOOLS[i].role)) {
                built = add_tool(tools, &TOOLS[i]);
            }
        }
    } else if (strcmp(method->valuestring, "tools/call") == 0) {
        call_tool(call, req, id, params);
        cJSON_Delete(request);
        return;
    } else {
        send_protocol_error(call, req, id, -32601,
                            "Method not found: \"%.200s\"", method->valuestring);
        cJSON_Delete(request);
        return;
    }
    if (built) {
        api_send_json(req, 200, response, call);
    } else {
        cJSON_Delete(response);
        send_protocol_error(call, req, id, -32603, "Internal error");
    }
    cJSON_Delete(request);
}
