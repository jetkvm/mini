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
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "jetkvm_access.h"
#include "jetkvm_hid_input.h"
#include "jetkvm_memory_policy.h"
#include "webrtc_transport.h"

#define API_QUEUE_LENGTH 3U
/* The methods of the control protocol run on this stack as they run on the
 * peer task's. In internal RAM: a method can write flash. */
#define API_TASK_STACK 16384U
#define API_TASK_PRIORITY 4
#define API_TASK_IDLE_MS 15000U
#define API_BODY_TIMEOUT_US 10000000LL
#define API_POINTER_EVENT_INTERVAL_US 50000LL
#define API_SCREENSHOT_TIMEOUT_MS 500U
#define API_WAIT_POLL_MS 100U
#define API_RESTART_DELAY_MS 500U
#define API_MACRO_POLL_MS 10U
#define API_MACRO_SLACK_MS 2000U
/* The HID worker sees a stop request at its next wake, after the USB write
 * in progress. */
#define API_MACRO_STOP_MS 200U

typedef enum {
    API_ROUTE_RPC,
    API_ROUTE_SCREENSHOT,
    API_ROUTE_MCP,
} api_route_t;

typedef struct {
    httpd_req_t *req;
    api_route_t route;
    jetkvm_api_identity_t identity;
    char *body;
    size_t body_size;
    bool has_region;
    bool bad_query;
    bool bad_region;
    bool bad_size;
    bool bad_quality;
    bool bad_wait;
    bool bad_timeout;
    bool bad_stable;
    bool bad_threshold;
    char region[48];
    char size[16];
    char quality[16];
    char wait[16];
    char timeout_ms[16];
    char stable_ms[16];
    char threshold[16];
} api_job_t;

static const char *TAG = "api";
static QueueHandle_t s_queue;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_task_running;
static int64_t s_last_pointer_event_us;

void api_delay_ms(uint32_t milliseconds)
{
    TickType_t ticks = pdMS_TO_TICKS(milliseconds + portTICK_PERIOD_MS - 1U);
    vTaskDelay(ticks > 0 ? ticks : 1);
}

static const char *status_line(int status)
{
    switch (status) {
    case 200: return "200 OK";
    case 202: return "202 Accepted";
    case 400: return "400 Bad Request";
    case 401: return "401 Unauthorized";
    case 403: return "403 Forbidden";
    case 409: return "409 Conflict";
    case 503: return "503 Service Unavailable";
    case 504: return "504 Gateway Timeout";
    default: return "500 Internal Server Error";
    }
}

void api_set_json_headers(httpd_req_t *req, int status)
{
    httpd_resp_set_status(req, status_line(status));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    if (status == 401) {
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Bearer");
    }
}

void api_send_json(httpd_req_t *req, int status, cJSON *response,
                   api_call_t *call)
{
    api_set_json_headers(req, status);
    if (response && call && call->reply &&
        cJSON_PrintPreallocated(response, call->reply,
                                (int)JETKVM_MEMORY_RPC_SCRATCH_BYTES, false)) {
        (void)httpd_resp_send(req, call->reply, HTTPD_RESP_USE_STRLEN);
    } else {
        char *text = response ? cJSON_PrintUnformatted(response) : NULL;
        if (text) {
            (void)httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
            cJSON_free(text);
        } else {
            httpd_resp_set_status(req, status_line(500));
            (void)httpd_resp_send(req, "{}", 2);
        }
    }
    cJSON_Delete(response);
}

void api_send_error(httpd_req_t *req, const cJSON *id,
                    const jetkvm_api_error_t *error, api_call_t *call)
{
    cJSON *response = cJSON_CreateObject();
    cJSON *body = NULL;
    cJSON *id_copy = id ? cJSON_Duplicate(id, true) : cJSON_CreateNull();
    bool built = response && id_copy &&
        cJSON_AddStringToObject(response, "jsonrpc", "2.0") &&
        cJSON_AddItemToObject(response, "id", id_copy);
    if (!built) {
        cJSON_Delete(id_copy);
    }
    built = built && (body = cJSON_AddObjectToObject(response, "error")) &&
        cJSON_AddNumberToObject(body, "code", error->code) &&
        cJSON_AddStringToObject(body, "message", error->message);
    if (!built) {
        cJSON_Delete(response);
        response = NULL;
    }
    api_send_json(req, error->status, response, call);
}

static jetkvm_api_error_t make_error(int status, int code, const char *format,
                                     ...)
{
    jetkvm_api_error_t error = { .status = status, .code = code };
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(error.message, sizeof(error.message), format, arguments);
    va_end(arguments);
    return error;
}

static bool add_pointer(cJSON *params, const char *name,
                        const jetkvm_api_point_t *point)
{
    cJSON *pointer = cJSON_AddObjectToObject(params, name);
    return pointer &&
        cJSON_AddNumberToObject(pointer, "x",
                                (double)point->pointer_x_ppm / 1000000.0) &&
        cJSON_AddNumberToObject(pointer, "y",
                                (double)point->pointer_y_ppm / 1000000.0);
}

void api_report_activity(const api_call_t *call, const char *action,
                         const jetkvm_api_point_t *pointer, bool click,
                         const jetkvm_api_point_t *drag_from)
{
    if (pointer && !click) {
        /* A pointer that a script moves at full rate would fill the event
         * slots of the data channel. */
        int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s_lock);
        bool skip = s_last_pointer_event_us != 0 &&
            now - s_last_pointer_event_us < API_POINTER_EVENT_INTERVAL_US;
        if (!skip) {
            s_last_pointer_event_us = now;
        }
        portEXIT_CRITICAL(&s_lock);
        if (skip) {
            return;
        }
    }
    cJSON *event = cJSON_CreateObject();
    cJSON *params = NULL;
    bool built = event &&
        cJSON_AddStringToObject(event, "jsonrpc", "2.0") &&
        cJSON_AddStringToObject(event, "method", "apiActivity") &&
        (params = cJSON_AddObjectToObject(event, "params")) &&
        cJSON_AddStringToObject(params, "token", call->identity.name) &&
        cJSON_AddStringToObject(params, "client", call->identity.client) &&
        cJSON_AddStringToObject(params, "action", action) &&
        (!pointer || add_pointer(params, "pointer", pointer)) &&
        (!click || cJSON_AddBoolToObject(params, "click", true)) &&
        (!drag_from || add_pointer(params, "dragFrom", drag_from));
    char text[768];
    if (built && cJSON_PrintPreallocated(event, text, sizeof(text), false)) {
        (void)webrtc_transport_send_rpc_notification((const uint8_t *)text,
                                                     strlen(text));
    }
    cJSON_Delete(event);
}

static void api_state_changed(bool enabled, bool person_control)
{
    char event[128];
    int length = snprintf(
        event, sizeof(event),
        "{\"jsonrpc\":\"2.0\",\"method\":\"apiAccessState\",\"params\":"
        "{\"enabled\":%s,\"personControl\":%s}}",
        enabled ? "true" : "false", person_control ? "true" : "false");
    (void)webrtc_transport_send_rpc_notification((const uint8_t *)event,
                                                 (size_t)length);
}

bool api_method_allowed(const api_call_t *call, const char *method,
                        jetkvm_api_error_t *error)
{
    bool known = false;
    const char *name;
    for (size_t i = 0; !known && (name = jetkvm_control_rpc_method_name(i));
         ++i) {
        known = strcmp(name, method) == 0;
    }
    if (!known) {
        *error = make_error(200, -32601, "Method not found");
        return false;
    }
    if (jetkvm_api_method_refused(&call->identity, method, error)) {
        return false;
    }
    return !jetkvm_api_method_is_input(method) ||
           api_input_allowed(call, error);
}

bool api_input_allowed(const api_call_t *call, jetkvm_api_error_t *error)
{
    if (!jetkvm_api_input_allowed(&call->identity, error)) {
        return false;
    }
    if (jetkvm_hid_input_macro_busy()) {
        *error = make_error(409, JETKVM_API_ERROR_PERSON_INPUT,
                            "The keyboard is in use by a paste or a macro. "
                            "Wait a few seconds and try again.");
        return false;
    }
    return true;
}

bool api_wait_token_macro(const api_call_t *call, uint32_t run,
                          uint32_t steps_ms, jetkvm_api_error_t *error)
{
    const uint32_t budget_ms = steps_ms + API_MACRO_SLACK_MS;
    jetkvm_hid_input_token_macro_state_t state;
    bool cancelled = false;
    for (uint32_t waited = 0;
         (state = jetkvm_hid_input_token_macro_state(run)) ==
             JETKVM_HID_INPUT_TOKEN_MACRO_RUNNING;
         waited += API_MACRO_POLL_MS) {
        if (!jetkvm_api_input_allowed(&call->identity, error)) {
            jetkvm_hid_input_cancel_token_macro(run);
            return false;
        }
        if (!cancelled && waited >= budget_ms) {
            jetkvm_hid_input_cancel_token_macro(run);
            cancelled = true;
        }
        if (waited >= budget_ms + API_MACRO_STOP_MS) {
            break;
        }
        api_delay_ms(API_MACRO_POLL_MS);
    }
    if (state == JETKVM_HID_INPUT_TOKEN_MACRO_COMPLETED) {
        return true;
    }
    /* A key of a person, a browser that connects and the loss of USB end
     * the macro. Only the first is a refusal that has its own error. */
    if (jetkvm_api_input_allowed(&call->identity, error)) {
        *error = make_error(200, -32603,
                            "The input was stopped before the end. Take a "
                            "screenshot to see the result.");
    }
    return false;
}

static bool reply_with_error(api_call_t *call, const char *request,
                             size_t size, const jetkvm_api_error_t *error,
                             const char **reply, size_t *reply_size)
{
    cJSON *parsed = cJSON_ParseWithLength(request, size);
    cJSON *id = cJSON_DetachItemFromObjectCaseSensitive(parsed, "id");
    cJSON_Delete(parsed);
    cJSON *response = cJSON_CreateObject();
    cJSON *body = NULL;
    if (!id) {
        id = cJSON_CreateNull();
    }
    bool built = response && id &&
        cJSON_AddStringToObject(response, "jsonrpc", "2.0") &&
        cJSON_AddItemToObject(response, "id", id);
    if (!built) {
        cJSON_Delete(id);
    }
    built = built && (body = cJSON_AddObjectToObject(response, "error")) &&
        cJSON_AddNumberToObject(body, "code", error->code) &&
        cJSON_AddStringToObject(body, "message", error->message) &&
        cJSON_PrintPreallocated(response, call->reply,
                                (int)JETKVM_MEMORY_RPC_SCRATCH_BYTES, false);
    cJSON_Delete(response);
    if (!built) {
        return false;
    }
    call->rpc_status = error->status;
    *reply = call->reply;
    *reply_size = strlen(call->reply);
    return true;
}

static bool token_still_allowed(void *ctx)
{
    const api_call_t *call = ctx;
    jetkvm_api_error_t error;
    return jetkvm_api_access_allowed(&call->identity, &error);
}

static void finish_worker_reply(api_call_t *call)
{
    if (call->worker_held) {
        rpc_worker_call_finish(&call->worker);
        call->worker_held = false;
    }
}

static bool has_bytes(const char *haystack, size_t haystack_size,
                      const char *needle)
{
    const size_t needle_size = strlen(needle);
    if (needle_size == 0U || needle_size > haystack_size) {
        return false;
    }
    for (size_t i = 0U; i + needle_size <= haystack_size; ++i) {
        if (memcmp(haystack + i, needle, needle_size) == 0) {
            return true;
        }
    }
    return false;
}

static bool try_run_actions_rpc(api_call_t *call, const char *request,
                                size_t size, const char **reply,
                                size_t *reply_size, bool *handled)
{
    *handled = false;
    if (!has_bytes(request, size, "\"runActions\"")) {
        return false;
    }
    cJSON *parsed = cJSON_ParseWithLength(request, size);
    const cJSON *method = cJSON_GetObjectItemCaseSensitive(parsed, "method");
    if (!cJSON_IsObject(parsed) || !cJSON_IsString(method) ||
        strcmp(method->valuestring, "runActions") != 0) {
        cJSON_Delete(parsed);
        return false;
    }
    *handled = true;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(parsed, "id");
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(parsed, "params");

    api_actions_outcome_t outcome = { .keep_screenshot = false };
    const bool ok = api_run_actions(call, params, &outcome);

    cJSON *response = cJSON_CreateObject();
    cJSON *id_copy = id ? cJSON_Duplicate(id, true) : cJSON_CreateNull();
    bool built = response && id_copy &&
                 cJSON_AddStringToObject(response, "jsonrpc", "2.0") &&
                 cJSON_AddItemToObject(response, "id", id_copy);
    if (!built) {
        cJSON_Delete(id_copy);
    } else if (ok) {
        built = cJSON_AddItemToObject(response, "result", outcome.result);
        if (built) {
            outcome.result = NULL;
        }
        call->rpc_status = 200;
    } else {
        cJSON *err = cJSON_AddObjectToObject(response, "error");
        built = err &&
                cJSON_AddNumberToObject(err, "code", outcome.error.code) &&
                cJSON_AddStringToObject(err, "message", outcome.error.message);
        if (built && outcome.error_data != NULL) {
            built = cJSON_AddItemToObject(err, "data", outcome.error_data);
            if (built) {
                outcome.error_data = NULL;
            }
        }
        call->rpc_status = outcome.error.status ? outcome.error.status : 200;
    }
    if (built) {
        built = cJSON_PrintPreallocated(
            response, call->reply, (int)JETKVM_MEMORY_RPC_SCRATCH_BYTES, false);
    }
    cJSON_Delete(response);
    cJSON_Delete(outcome.result);
    cJSON_Delete(outcome.error_data);
    jetkvm_video_screenshot_free(&outcome.screenshot);
    cJSON_Delete(parsed);
    if (!built) {
        return false;
    }
    *reply = call->reply;
    *reply_size = strlen(call->reply);
    return true;
}

bool api_rpc_run(api_call_t *call, const char *request, size_t size,
                 const char **reply, size_t *reply_size)
{
    finish_worker_reply(call);
    call->rpc_status = 200;
    call->effects.input_dropped = false;
    call->effects.macro_busy = false;
    call->effects.macro_run = 0U;
    bool handled = false;
    const bool actions_ok =
        try_run_actions_rpc(call, request, size, reply, reply_size, &handled);
    if (handled) {
        return actions_ok;
    }
    /* A method that blocks runs on its RPC worker, behind the requests of
     * the session. */
    jetkvm_api_error_t error;
    if (rpc_worker_call((const uint8_t *)request, size, token_still_allowed,
                        call, &call->worker)) {
        call->worker_held = true;
        *reply = rpc_worker_reply_text(&call->worker);
        *reply_size = call->worker.length;
        if (call->worker.length == 0 &&
            !jetkvm_api_access_allowed(&call->identity, &error)) {
            return reply_with_error(call, request, size, &error, reply,
                                    reply_size);
        }
        return call->worker.length > 0;
    }
    size_t written = 0;
    if (webrtc_api_rpc_dispatch((const uint8_t *)request, size,
                                call->reply,
                                JETKVM_MEMORY_RPC_SCRATCH_BYTES, &written,
                                &call->effects) !=
        JETKVM_CONTROL_RESPONSE_READY) {
        jetkvm_hid_input_cancel_token_macro(call->effects.macro_run);
        return false;
    }
    *reply = call->reply;
    *reply_size = written;
    if (call->effects.macro_busy) {
        error = make_error(409, JETKVM_API_ERROR_PERSON_INPUT,
                           "The keyboard is in use by a paste or a macro. "
                           "Wait a few seconds and try again.");
        return reply_with_error(call, request, size, &error, reply,
                                reply_size);
    }
    if (call->effects.input_dropped) {
        error = make_error(200, -32603,
                           "the JetKVM could not send the input: its USB "
                           "connection to the computer is not ready");
        return reply_with_error(call, request, size, &error, reply,
                                reply_size);
    }
    if (call->effects.macro_run != 0U &&
        !api_wait_token_macro(call, call->effects.macro_run,
                              call->effects.macro_ms, &error)) {
        return reply_with_error(call, request, size, &error, reply,
                                reply_size);
    }
    return true;
}

const char *api_screenshot(const jetkvm_video_screenshot_request_t *request,
                           jetkvm_video_screenshot_t *screenshot)
{
    jetkvm_video_screenshot_request_t timed = *request;
    timed.timeout_ms = API_SCREENSHOT_TIMEOUT_MS;
    switch (jetkvm_video_screenshot(&timed, screenshot)) {
    case JETKVM_VIDEO_SCREENSHOT_OK:
        return NULL;
    case JETKVM_VIDEO_SCREENSHOT_NO_SIGNAL:
        return "the connected computer sends no picture";
    case JETKVM_VIDEO_SCREENSHOT_GUEST_VIDEO:
        return "this release of OS Services cannot send screenshots, and it "
               "sends the video. Install OS Services 0.4.7 or later. Or a "
               "person can turn off Video in the OS Services settings of the "
               "web UI. An Admin token can call setOsServicesSettings with "
               "settings {\"video_enabled\": false}";
    case JETKVM_VIDEO_SCREENSHOT_GUEST_SWITCHING:
        return "the video is switching between OS Services and the HDMI "
               "capture. Try again in a few seconds";
    case JETKVM_VIDEO_SCREENSHOT_GUEST_NOT_SENT:
        return "the screenshot request could not be sent to OS Services";
    case JETKVM_VIDEO_SCREENSHOT_GUEST_NO_ANSWER:
        return "OS Services did not send the screenshot";
    case JETKVM_VIDEO_SCREENSHOT_GUEST_FAILED:
        return "OS Services could not make the screenshot";
    case JETKVM_VIDEO_SCREENSHOT_GUEST_TOO_LARGE:
        return "the screenshot of OS Services is too large for the JetKVM";
    case JETKVM_VIDEO_SCREENSHOT_GUEST_WRONG_IMAGE:
        return "OS Services sent a screenshot that is not the image it "
               "describes";
    case JETKVM_VIDEO_SCREENSHOT_SUSPENDED:
        return "a screenshot is not available while the JetKVM installs an "
               "update. Try again when that is done";
    case JETKVM_VIDEO_SCREENSHOT_INVALID_REGION:
        return "the region is not inside the screen";
    case JETKVM_VIDEO_SCREENSHOT_NO_MEMORY:
        return "the JetKVM has no memory free for a screenshot. Try again";
    case JETKVM_VIDEO_SCREENSHOT_SESSION_START:
        return "a person connects to the JetKVM at this moment. Try again";
    default:
        return "the JetKVM could not make the screenshot";
    }
}

typedef struct {
    uint16_t source_width;
    uint16_t source_height;
    uint16_t width;
    uint16_t height;
    uint16_t shown_width;
    uint16_t shown_height;
    uint32_t fingerprint;
    bool has_signature;
    bool guest;
    uint8_t signature[JETKVM_VIDEO_SCREENSHOT_SIG_BYTES];
} wait_sample_t;

typedef struct {
    wait_sample_t ref;
    wait_sample_t curr;
    jetkvm_video_screenshot_t probe;
} wait_state_t;

static uint32_t fnv1a_bytes(const uint8_t *data, size_t size)
{
    uint32_t hash = 2166136261U;
    for (size_t i = 0U; i < size; ++i) {
        hash = (hash ^ data[i]) * 16777619U;
    }
    return hash;
}

static void wait_sample_from_probe(const jetkvm_video_screenshot_t *probe,
                                   wait_sample_t *sample)
{
    sample->source_width = probe->source_width;
    sample->source_height = probe->source_height;
    sample->width = probe->width;
    sample->height = probe->height;
    sample->shown_width = probe->shown_width;
    sample->shown_height = probe->shown_height;
    sample->guest = probe->guest;
    if (probe->guest && probe->jpeg != NULL) {
        sample->fingerprint = fnv1a_bytes(probe->jpeg, probe->jpeg_size);
        sample->has_signature = false;
    } else {
        sample->fingerprint = probe->fingerprint;
        sample->has_signature = probe->has_signature;
        if (probe->has_signature) {
            memcpy(sample->signature, probe->signature,
                   sizeof(sample->signature));
        }
    }
}

static bool wait_samples_changed(const wait_sample_t *a,
                                 const wait_sample_t *b,
                                 uint16_t threshold_permille)
{
    if (a->source_width != b->source_width ||
        a->source_height != b->source_height) {
        return true;
    }
    if (threshold_permille == 0U) {
        return a->fingerprint != b->fingerprint;
    }
    if (a->has_signature && b->has_signature) {
        return jetkvm_video_screenshot_signature_diff_permille(
                   a->signature, b->signature) > threshold_permille;
    }
    return a->fingerprint != b->fingerprint;
}

static uint32_t wait_elapsed_ms(int64_t start_us)
{
    const int64_t delta = esp_timer_get_time() - start_us;
    return delta > 0 ? (uint32_t)(delta / 1000LL) : 0U;
}

static bool wait_access_allowed(const api_call_t *call, bool check_input,
                                jetkvm_api_error_t *auth_error)
{
    return check_input ?
        jetkvm_api_input_allowed(&call->identity, auth_error) :
        jetkvm_api_access_allowed(&call->identity, auth_error);
}

api_wait_outcome_t api_wait_for_screen(const api_call_t *call,
                                       const api_wait_options_t *options,
                                       jetkvm_video_screenshot_t *screenshot,
                                       uint32_t *elapsed_ms,
                                       jetkvm_api_error_t *auth_error,
                                       const char **reason)
{
    jetkvm_api_error_t local_auth = { 0 };
    jetkvm_api_error_t *auth_out = auth_error ? auth_error : &local_auth;
    const char *local_reason = NULL;
    const char **reason_out = reason ? reason : &local_reason;
    *reason_out = NULL;
    *screenshot = (jetkvm_video_screenshot_t) { 0 };
    if (elapsed_ms != NULL) {
        *elapsed_ms = 0U;
    }

    const int64_t start_us = esp_timer_get_time();
    if (!wait_access_allowed(call, options->check_input, auth_out)) {
        return API_WAIT_AUTH_ERROR;
    }
    /* Keep samples and probe storage off the 16 KiB API task stack. */
    wait_state_t *state = jetkvm_memory_policy_control_alloc(sizeof(*state));
    if (state == NULL) {
        *reason_out = "the JetKVM has no memory free for a screenshot. Try again";
        return API_WAIT_SCREENSHOT_ERROR;
    }
    memset(state, 0, sizeof(*state));

    const uint32_t timeout_ms =
        options->timeout_ms > JETKVM_API_WAIT_TIMEOUT_MAX_MS ?
            JETKVM_API_WAIT_TIMEOUT_MAX_MS : options->timeout_ms;
    const uint32_t stable_ms =
        options->stable_ms > JETKVM_API_WAIT_TIMEOUT_MAX_MS ?
            JETKVM_API_WAIT_TIMEOUT_MAX_MS : options->stable_ms;
    const int64_t deadline_us = start_us + (int64_t)timeout_ms * 1000LL;
    const jetkvm_video_screenshot_request_t probe_req = {
        .crop_x = options->shot.crop_x,
        .crop_y = options->shot.crop_y,
        .crop_width = options->shot.crop_width,
        .crop_height = options->shot.crop_height,
        .fingerprint_only = true,
        .settle_ms = options->mode == JETKVM_API_WAIT_STABLE ?
            (uint16_t)(stable_ms < timeout_ms ? stable_ms : timeout_ms) : 0U,
    };

    api_wait_outcome_t outcome = API_WAIT_SCREENSHOT_ERROR;
    const char *err = api_screenshot(&probe_req, &state->probe);
    if (err != NULL) {
        *reason_out = err;
        goto done;
    }
    wait_sample_from_probe(&state->probe, &state->ref);
    const uint16_t baseline_w = state->ref.source_width;
    const uint16_t baseline_h = state->ref.source_height;
    if (options->mode == JETKVM_API_WAIT_STABLE && state->probe.guest &&
        state->probe.jpeg != NULL) {
        if (options->no_jpeg) {
            jetkvm_video_screenshot_free(&state->probe);
        }
        *screenshot = state->probe;
        state->probe.jpeg = NULL;
        state->probe.jpeg_size = 0U;
        outcome = API_WAIT_OK;
        goto done;
    }
    jetkvm_video_screenshot_free(&state->probe);
    state->curr = state->ref;

    bool matched = false;
    if (options->mode == JETKVM_API_WAIT_CHANGE) {
        for (;;) {
            const int64_t now_us = esp_timer_get_time();
            if (now_us >= deadline_us) {
                break;
            }
            const int64_t rem_us = deadline_us - now_us;
            uint32_t delay = (uint32_t)((rem_us + 999LL) / 1000LL);
            if (delay > API_WAIT_POLL_MS) {
                delay = API_WAIT_POLL_MS;
            }
            api_delay_ms(delay);
            if (!wait_access_allowed(call, options->check_input, auth_out)) {
                outcome = API_WAIT_AUTH_ERROR;
                goto done;
            }
            err = api_screenshot(&probe_req, &state->probe);
            if (err != NULL) {
                if (options->shot.crop_width != 0U &&
                    state->probe.source_width != 0U &&
                    (state->probe.source_width != baseline_w ||
                     state->probe.source_height != baseline_h)) {
                    err = "the screen changed its resolution. Try again";
                }
                *reason_out = err;
                goto done;
            }
            wait_sample_from_probe(&state->probe, &state->curr);
            jetkvm_video_screenshot_free(&state->probe);
            if (wait_samples_changed(&state->ref, &state->curr,
                                     options->threshold_permille)) {
                matched = true;
                break;
            }
        }
    } else if (options->mode == JETKVM_API_WAIT_STABLE) {
        matched = stable_ms == 0U;
        int64_t stable_since_us = esp_timer_get_time();
        const int64_t stable_us = (int64_t)stable_ms * 1000LL;
        while (!matched) {
            const int64_t now_us = esp_timer_get_time();
            if (now_us - stable_since_us >= stable_us) {
                matched = true;
                break;
            }
            if (now_us >= deadline_us) {
                break;
            }
            const int64_t target_us =
                stable_since_us + stable_us < deadline_us ?
                    stable_since_us + stable_us : deadline_us;
            const int64_t rem_us = target_us - now_us;
            uint32_t delay = (uint32_t)((rem_us + 999LL) / 1000LL);
            if (delay > API_WAIT_POLL_MS) {
                delay = API_WAIT_POLL_MS;
            }
            if (delay > 0U) {
                api_delay_ms(delay);
            }
            if (!wait_access_allowed(call, options->check_input, auth_out)) {
                outcome = API_WAIT_AUTH_ERROR;
                goto done;
            }
            err = api_screenshot(&probe_req, &state->probe);
            if (err != NULL) {
                if (options->shot.crop_width != 0U &&
                    state->probe.source_width != 0U &&
                    (state->probe.source_width != baseline_w ||
                     state->probe.source_height != baseline_h)) {
                    err = "the screen changed its resolution. Try again";
                }
                *reason_out = err;
                goto done;
            }
            const int64_t poll_us = esp_timer_get_time();
            if (state->probe.guest && state->probe.jpeg != NULL) {
                if (options->no_jpeg) {
                    jetkvm_video_screenshot_free(&state->probe);
                }
                *screenshot = state->probe;
                state->probe.jpeg = NULL;
                state->probe.jpeg_size = 0U;
                if (options->shot.crop_width != 0U &&
                    (screenshot->source_width != baseline_w ||
                     screenshot->source_height != baseline_h)) {
                    jetkvm_video_screenshot_free(screenshot);
                    *reason_out = "the screen changed its resolution. Try again";
                    goto done;
                }
                outcome = API_WAIT_OK;
                goto done;
            }
            wait_sample_from_probe(&state->probe, &state->curr);
            jetkvm_video_screenshot_free(&state->probe);
            if (wait_samples_changed(&state->ref, &state->curr,
                                     options->threshold_permille)) {
                state->ref = state->curr;
                stable_since_us = poll_us;
            } else if (poll_us - stable_since_us >= stable_us) {
                matched = true;
            }
        }
    }

    if (!matched) {
        outcome = API_WAIT_TIMEOUT;
        goto done;
    }

    if (options->no_jpeg) {
        if (options->shot.crop_width != 0U &&
            (state->curr.source_width != baseline_w ||
             state->curr.source_height != baseline_h)) {
            *reason_out = "the screen changed its resolution. Try again";
            goto done;
        }
        screenshot->source_width = state->curr.source_width;
        screenshot->source_height = state->curr.source_height;
        screenshot->width = state->curr.width;
        screenshot->height = state->curr.height;
        screenshot->shown_width = state->curr.shown_width;
        screenshot->shown_height = state->curr.shown_height;
        screenshot->guest = state->curr.guest;
        outcome = API_WAIT_OK;
        goto done;
    }

    if (!wait_access_allowed(call, options->check_input, auth_out)) {
        outcome = API_WAIT_AUTH_ERROR;
        goto done;
    }
    err = api_screenshot(&options->shot, screenshot);
    if (err != NULL) {
        *reason_out = err;
        goto done;
    }
    if (options->shot.crop_width != 0U &&
        (screenshot->source_width != baseline_w ||
         screenshot->source_height != baseline_h)) {
        jetkvm_video_screenshot_free(screenshot);
        *reason_out = "the screen changed its resolution. Try again";
        goto done;
    }
    outcome = API_WAIT_OK;

done:
    if (elapsed_ms != NULL) {
        *elapsed_ms = wait_elapsed_ms(start_us);
    }
    jetkvm_video_screenshot_free(&state->probe);
    jetkvm_memory_policy_control_free(state);
    return outcome;
}

static void report_input_activity(const api_call_t *call, const char *method,
                                  const cJSON *params)
{
    if (strcmp(method, "runActions") == 0) {
        return;
    }
    if (strcmp(method, "absMouseReport") == 0) {
        const cJSON *x = cJSON_GetObjectItemCaseSensitive(params, "x");
        const cJSON *y = cJSON_GetObjectItemCaseSensitive(params, "y");
        const cJSON *buttons =
            cJSON_GetObjectItemCaseSensitive(params, "buttons");
        bool pressed = cJSON_IsNumber(buttons) && buttons->valuedouble != 0;
        jetkvm_api_point_t point = {
            .pointer_x_ppm = cJSON_IsNumber(x) ?
                (int)(x->valuedouble * 1000000.0 / JETKVM_API_ABS_MOUSE_MAX) : 0,
            .pointer_y_ppm = cJSON_IsNumber(y) ?
                (int)(y->valuedouble * 1000000.0 / JETKVM_API_ABS_MOUSE_MAX) : 0,
        };
        api_report_activity(call, pressed ? "Pressed a mouse button" :
                                            "Moved the pointer",
                            &point, pressed, NULL);
    } else if (strcmp(method, "relMouseReport") == 0) {
        api_report_activity(call, "Moved the mouse", NULL, false, NULL);
    } else if (strcmp(method, "wheelReport") == 0) {
        api_report_activity(call, "Scrolled", NULL, false, NULL);
    } else {
        api_report_activity(call, "Pressed keys", NULL, false, NULL);
    }
}

static bool reply_has_result(const char *reply, size_t size)
{
    cJSON *parsed = cJSON_ParseWithLength(reply, size);
    bool result = parsed &&
        cJSON_GetObjectItemCaseSensitive(parsed, "result") != NULL;
    cJSON_Delete(parsed);
    return result;
}

static void run_rpc(const api_job_t *job, api_call_t *call)
{
    cJSON *request = cJSON_ParseWithLength(job->body, job->body_size);
    const cJSON *method = cJSON_GetObjectItemCaseSensitive(request, "method");
    jetkvm_api_error_t error;
    if (!cJSON_IsObject(request) || !cJSON_IsString(method) ||
        method->valuestring[0] == '\0') {
        error = make_error(
            400, -32700,
            "Send one JSON-RPC 2.0 request object with a method.");
        api_send_error(job->req, NULL, &error, call);
        cJSON_Delete(request);
        return;
    }
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(request, "id");
    if (!api_method_allowed(call, method->valuestring, &error)) {
        api_send_error(job->req, id, &error, call);
        cJSON_Delete(request);
        return;
    }

    /* JetKVM answers a request without "jsonrpc" or without an id too. The
     * dispatcher here answers neither, so the request gets both. */
    const char *text = job->body;
    size_t size = job->body_size;
    char *printed = NULL;
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(request, "jsonrpc");
    bool ready = true;
    if (!id || !cJSON_IsString(version) ||
        strcmp(version->valuestring, "2.0") != 0) {
        cJSON_DeleteItemFromObjectCaseSensitive(request, "jsonrpc");
        ready = cJSON_AddStringToObject(request, "jsonrpc", "2.0") &&
                (id || cJSON_AddNullToObject(request, "id")) &&
                (printed = cJSON_PrintUnformatted(request));
        if (ready) {
            text = printed;
            size = strlen(printed);
            id = cJSON_GetObjectItemCaseSensitive(request, "id");
        }
    }

    const char *reply = NULL;
    size_t reply_size = 0;
    if (ready && api_rpc_run(call, text, size, &reply, &reply_size)) {
        api_set_json_headers(job->req, call->rpc_status);
        (void)httpd_resp_send(job->req, reply, (ssize_t)reply_size);
        if (jetkvm_api_method_is_input(method->valuestring) &&
            reply_has_result(reply, reply_size)) {
            report_input_activity(
                call, method->valuestring,
                cJSON_GetObjectItemCaseSensitive(request, "params"));
        }
    } else {
        ESP_LOGW(TAG, "no reply to %s of token %s", method->valuestring,
                 call->identity.name);
        error = make_error(200, -32603, "Internal error");
        api_send_error(job->req, id, &error, call);
    }
    cJSON_free(printed);
    cJSON_Delete(request);
}

static void run_screenshot(const api_job_t *job, api_call_t *call)
{
    jetkvm_video_screenshot_request_t request = { 0 };
    jetkvm_video_screenshot_t screenshot = { 0 };
    jetkvm_api_error_t error;
    const char *reason = NULL;
    bool full_size = false;
    uint8_t quality = 0U;
    jetkvm_api_wait_mode_t wait_mode = JETKVM_API_WAIT_NONE;
    uint32_t timeout_ms = JETKVM_API_WAIT_TIMEOUT_DEFAULT_MS;
    uint32_t stable_ms = JETKVM_API_WAIT_STABLE_DEFAULT_MS;
    uint16_t threshold_permille = JETKVM_API_WAIT_THRESHOLD_DEFAULT_PERMILLE;
    if (job->bad_query) {
        error = make_error(400, -32602, "the query string is too long");
        api_send_error(job->req, NULL, &error, call);
        return;
    }
    if (job->bad_size ||
        !jetkvm_api_screenshot_size_parse(job->size, &full_size)) {
        error = make_error(400, -32602, "size must be full, or left out");
        api_send_error(job->req, NULL, &error, call);
        return;
    }
    if (job->bad_quality ||
        !jetkvm_api_screenshot_quality_parse(job->quality, &quality)) {
        error = make_error(400, -32602,
                           "quality must be an integer from 1 to 100");
        api_send_error(job->req, NULL, &error, call);
        return;
    }
    if (job->bad_wait ||
        !jetkvm_api_wait_mode_parse(job->wait, false, &wait_mode)) {
        error = make_error(400, -32602, "wait must be change or stable");
        api_send_error(job->req, NULL, &error, call);
        return;
    }
    if (job->bad_timeout ||
        !jetkvm_api_uint_range_parse(job->timeout_ms, 0U,
                                     JETKVM_API_WAIT_TIMEOUT_MAX_MS,
                                     JETKVM_API_WAIT_TIMEOUT_DEFAULT_MS,
                                     &timeout_ms)) {
        error = make_error(400, -32602, "timeout_ms must be 0 to 30000");
        api_send_error(job->req, NULL, &error, call);
        return;
    }
    if (job->bad_stable ||
        !jetkvm_api_uint_range_parse(job->stable_ms, 0U,
                                     JETKVM_API_WAIT_TIMEOUT_MAX_MS,
                                     JETKVM_API_WAIT_STABLE_DEFAULT_MS,
                                     &stable_ms)) {
        error = make_error(400, -32602, "stable_ms must be 0 to 30000");
        api_send_error(job->req, NULL, &error, call);
        return;
    }
    if (job->bad_threshold ||
        !jetkvm_api_threshold_parse(job->threshold, &threshold_permille)) {
        error = make_error(400, -32602, "threshold must be 0 to 100");
        api_send_error(job->req, NULL, &error, call);
        return;
    }
    if (job->bad_region) {
        error = make_error(400, -32602,
                           "region must be x,y,width,height in pixels of "
                           "the screenshot");
        api_send_error(job->req, NULL, &error, call);
        return;
    }
    if (full_size) {
        request.max_width = JETKVM_VIDEO_SCREENSHOT_FULL_MAX_WIDTH;
        request.max_height = JETKVM_VIDEO_SCREENSHOT_FULL_MAX_HEIGHT;
    }
    request.jpeg_quality = quality;
    uint16_t probe_width = 0;
    uint16_t probe_height = 0;
    if (job->has_region) {
        jetkvm_api_region_t view;
        jetkvm_api_region_t source;
        if (!jetkvm_api_region_parse(job->region, &view)) {
            error = make_error(400, -32602,
                               "region must be x,y,width,height in pixels "
                               "of the screenshot");
            api_send_error(job->req, NULL, &error, call);
            return;
        }
        const jetkvm_video_screenshot_request_t probe = {
            .sizes_only = true,
        };
        reason = api_screenshot(&probe, &screenshot);
        const jetkvm_api_screen_t screen = {
            .source_width = screenshot.source_width,
            .source_height = screenshot.source_height,
            .shown_width = screenshot.shown_width,
            .shown_height = screenshot.shown_height,
            .view_width = screenshot.width,
            .view_height = screenshot.height,
        };
        if (!reason && !jetkvm_api_screen_region(&screen, &view, &source)) {
            error = make_error(400, -32602,
                               "the region must be inside the %dx%d screenshot",
                               screen.view_width, screen.view_height);
            api_send_error(job->req, NULL, &error, call);
            return;
        }
        if (!reason) {
            request.crop_x = (uint16_t)source.x;
            request.crop_y = (uint16_t)source.y;
            request.crop_width = (uint16_t)source.width;
            request.crop_height = (uint16_t)source.height;
            probe_width = screenshot.source_width;
            probe_height = screenshot.source_height;
        }
    }
    if (!reason) {
        if (wait_mode != JETKVM_API_WAIT_NONE) {
            const api_wait_options_t wait_options = {
                .mode = wait_mode,
                .timeout_ms = timeout_ms,
                .stable_ms = stable_ms,
                .threshold_permille = threshold_permille,
                .no_jpeg = false,
                .shot = request,
            };
            jetkvm_api_error_t auth_error = { 0 };
            const api_wait_outcome_t outcome = api_wait_for_screen(
                call, &wait_options, &screenshot, NULL, &auth_error, &reason);
            if (outcome == API_WAIT_AUTH_ERROR) {
                api_send_error(job->req, NULL, &auth_error, call);
                return;
            }
            if (outcome == API_WAIT_TIMEOUT) {
                static const char timed_out[] =
                    "{\"changed\":false,\"timed_out\":true}";
                api_set_json_headers(job->req, 200);
                (void)httpd_resp_send(job->req, timed_out,
                                      sizeof(timed_out) - 1U);
                return;
            }
        } else {
            reason = api_screenshot(&request, &screenshot);
        }
        if (!reason && job->has_region &&
            (screenshot.source_width != probe_width ||
             screenshot.source_height != probe_height)) {
            jetkvm_video_screenshot_free(&screenshot);
            reason = "the screen changed its resolution. Try again";
        }
    }
    if (reason) {
        ESP_LOGW(TAG, "no screenshot for token %s: %s", call->identity.name,
                 reason);
        error = make_error(503, -32603, "%s", reason);
        api_send_error(job->req, NULL, &error, call);
        return;
    }
    char screen_w[16];
    char screen_h[16];
    char image_w[16];
    char image_h[16];
    snprintf(screen_w, sizeof(screen_w), "%u",
             (unsigned)screenshot.source_width);
    snprintf(screen_h, sizeof(screen_h), "%u",
             (unsigned)screenshot.source_height);
    snprintf(image_w, sizeof(image_w), "%u", (unsigned)screenshot.jpeg_width);
    snprintf(image_h, sizeof(image_h), "%u", (unsigned)screenshot.jpeg_height);
    api_report_activity(call, "Took a screenshot", NULL, false, NULL);
    httpd_resp_set_type(job->req, "image/jpeg");
    httpd_resp_set_hdr(job->req, "Cache-Control", "no-store");
    /* httpd_resp_set_hdr stores pointers, so these buffers must stay alive
     * until httpd_resp_send completes. */
    httpd_resp_set_hdr(job->req, "X-Screen-Width", screen_w);
    httpd_resp_set_hdr(job->req, "X-Screen-Height", screen_h);
    httpd_resp_set_hdr(job->req, "X-Image-Width", image_w);
    httpd_resp_set_hdr(job->req, "X-Image-Height", image_h);
    (void)httpd_resp_send(job->req, (const char *)screenshot.jpeg,
                          (ssize_t)screenshot.jpeg_size);
    jetkvm_video_screenshot_free(&screenshot);
}

static void free_job(api_job_t *job)
{
    jetkvm_memory_policy_control_free(job->body);
    jetkvm_memory_policy_control_free(job);
}

static void run_job(api_job_t *job, api_call_t *call)
{
    jetkvm_api_error_t refused;
    if (!call || !call->reply) {
        const jetkvm_api_error_t error = make_error(
            503, -32603, "The JetKVM has no memory free for this call. Try again.");
        api_send_error(job->req, NULL, &error, NULL);
    } else if (!jetkvm_api_access_allowed(&job->identity, &refused)) {
        /* The call waited behind others: a person can have revoked the
         * token or turned API access off since the HTTP task checked it. */
        api_send_error(job->req, NULL, &refused, call);
    } else {
        call->identity = job->identity;
        call->effects = (api_rpc_effects_t) { 0 };
        call->worker_held = false;
        switch (job->route) {
        case API_ROUTE_RPC:
            run_rpc(job, call);
            break;
        case API_ROUTE_SCREENSHOT:
            run_screenshot(job, call);
            break;
        case API_ROUTE_MCP:
            api_mcp_handle(call, job->req, job->body, job->body_size);
            break;
        }
    }
    (void)httpd_req_async_handler_complete(job->req);
    free_job(job);
    if (call) {
        /* The restart or the deregistration that a reply announced starts
         * only now, with the HTTP response sent. */
        finish_worker_reply(call);
        if (call->effects.restart) {
            api_delay_ms(API_RESTART_DELAY_MS);
            esp_restart();
        }
    }
}

static void api_task(void *arg)
{
    (void)arg;
    api_call_t *call = jetkvm_memory_policy_control_alloc(sizeof(*call));
    if (call) {
        memset(call, 0, sizeof(*call));
        call->reply = heap_caps_aligned_alloc(
            64U, JETKVM_MEMORY_RPC_SCRATCH_BYTES,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    for (;;) {
        api_job_t *job = NULL;
        if (xQueueReceive(s_queue, &job, pdMS_TO_TICKS(API_TASK_IDLE_MS)) ==
            pdTRUE) {
            run_job(job, call);
            continue;
        }
        portENTER_CRITICAL(&s_lock);
        bool stop = uxQueueMessagesWaiting(s_queue) == 0;
        if (stop) {
            s_task_running = false;
        }
        portEXIT_CRITICAL(&s_lock);
        if (stop) {
            break;
        }
    }
    ESP_LOGI(TAG, "API task ends: stack low mark %u bytes",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    if (call) {
        heap_caps_free(call->reply);
    }
    jetkvm_memory_policy_control_free(call);
    vTaskDeleteWithCaps(NULL);
}

/* The handler runs on the server's task only, so one handler at a time
 * starts the task. */
static bool ensure_task(void)
{
    portENTER_CRITICAL(&s_lock);
    bool start = !s_task_running;
    s_task_running = true;
    portEXIT_CRITICAL(&s_lock);
    if (!start) {
        return true;
    }
    if (xTaskCreateWithCaps(api_task, "jk_api", API_TASK_STACK, NULL,
                            API_TASK_PRIORITY, NULL,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == pdPASS) {
        return true;
    }
    portENTER_CRITICAL(&s_lock);
    s_task_running = false;
    portEXIT_CRITICAL(&s_lock);
    return false;
}

static esp_err_t receive_body(httpd_req_t *req, char **body)
{
    char *buffer = jetkvm_memory_policy_control_alloc(req->content_len + 1U);
    if (!buffer) {
        return ESP_ERR_NO_MEM;
    }
    int64_t deadline = esp_timer_get_time() + API_BODY_TIMEOUT_US;
    size_t received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, buffer + received,
                                 req->content_len - received);
        if (ret > 0) {
            received += (size_t)ret;
        }
        if ((ret <= 0 && ret != HTTPD_SOCK_ERR_TIMEOUT) ||
            (received < req->content_len &&
             esp_timer_get_time() >= deadline)) {
            jetkvm_memory_policy_control_free(buffer);
            return ESP_FAIL;
        }
    }
    buffer[received] = '\0';
    *body = buffer;
    return ESP_OK;
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' :
           c >= 'a' && c <= 'f' ? c - 'a' + 10 :
           c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void percent_decode(char *text)
{
    char *out = text;
    for (const char *in = text; *in; ++in) {
        if (in[0] == '%' && hex_digit(in[1]) >= 0 && hex_digit(in[2]) >= 0) {
            *out++ = (char)(hex_digit(in[1]) * 16 + hex_digit(in[2]));
            in += 2;
        } else {
            *out++ = *in == '+' ? ' ' : *in;
        }
    }
    *out = '\0';
}

static esp_err_t api_handler(httpd_req_t *req)
{
    if (jetkvm_access_check_host(req) != ESP_OK) {
        return jetkvm_access_rejection_result(req);
    }
    const api_route_t route = (api_route_t)(uintptr_t)req->user_ctx;

    /* A header longer than any token gets the answer of an unknown token. */
    char authorization[160] = "Bearer -";
    size_t length = httpd_req_get_hdr_value_len(req, "Authorization");
    if (length == 0) {
        authorization[0] = '\0';
    } else if (length < sizeof(authorization)) {
        (void)httpd_req_get_hdr_value_str(req, "Authorization", authorization,
                                          sizeof(authorization));
    }
    jetkvm_api_identity_t identity;
    jetkvm_api_error_t error;
    if (!jetkvm_api_authenticate(authorization, &identity, &error)) {
        api_send_error(req, NULL, &error, NULL);
        return ESP_OK;
    }

    api_job_t *job = jetkvm_memory_policy_control_alloc(sizeof(*job));
    if (!job) {
        error = make_error(503, -32603,
                           "The JetKVM has no memory free for this call. Try again.");
        api_send_error(req, NULL, &error, NULL);
        return ESP_OK;
    }
    memset(job, 0, sizeof(*job));
    job->route = route;
    job->identity = identity;
    if (route == API_ROUTE_SCREENSHOT) {
        char query[256];
        if (httpd_req_get_url_query_len(req) >= sizeof(query)) {
            job->bad_query = true;
        } else if (httpd_req_get_url_query_str(req, query, sizeof(query)) ==
                   ESP_OK) {
            esp_err_t found = httpd_query_key_value(
                query, "region", job->region, sizeof(job->region));
            job->bad_region = found == ESP_ERR_HTTPD_RESULT_TRUNC;
            job->has_region = found == ESP_OK && job->region[0] != '\0';
            if (found == ESP_OK) {
                percent_decode(job->region);
            }
            found = httpd_query_key_value(
                query, "size", job->size, sizeof(job->size));
            job->bad_size = found == ESP_ERR_HTTPD_RESULT_TRUNC;
            if (found == ESP_OK) {
                percent_decode(job->size);
            }
            found = httpd_query_key_value(
                query, "quality", job->quality, sizeof(job->quality));
            job->bad_quality = found == ESP_ERR_HTTPD_RESULT_TRUNC;
            if (found == ESP_OK) {
                percent_decode(job->quality);
            }
            found = httpd_query_key_value(
                query, "wait", job->wait, sizeof(job->wait));
            job->bad_wait = found == ESP_ERR_HTTPD_RESULT_TRUNC;
            if (found == ESP_OK) {
                percent_decode(job->wait);
            }
            found = httpd_query_key_value(
                query, "timeout_ms", job->timeout_ms, sizeof(job->timeout_ms));
            job->bad_timeout = found == ESP_ERR_HTTPD_RESULT_TRUNC;
            if (found == ESP_OK) {
                percent_decode(job->timeout_ms);
            }
            found = httpd_query_key_value(
                query, "stable_ms", job->stable_ms, sizeof(job->stable_ms));
            job->bad_stable = found == ESP_ERR_HTTPD_RESULT_TRUNC;
            if (found == ESP_OK) {
                percent_decode(job->stable_ms);
            }
            found = httpd_query_key_value(
                query, "threshold", job->threshold, sizeof(job->threshold));
            job->bad_threshold = found == ESP_ERR_HTTPD_RESULT_TRUNC;
            if (found == ESP_OK) {
                percent_decode(job->threshold);
            }
        }
    } else if (req->content_len == 0 || req->content_len > API_BODY_MAX) {
        error = make_error(
            400, -32700,
            "Send one JSON-RPC 2.0 request object with a method.");
        api_send_error(req, NULL, &error, NULL);
        free_job(job);
        return ESP_OK;
    } else {
        esp_err_t err = receive_body(req, &job->body);
        if (err != ESP_OK) {
            free_job(job);
            return err;
        }
        job->body_size = req->content_len;
    }

    /* A tool call types for up to a minute and a screenshot waits for a
     * picture, and the server's task serves every other connection: the
     * work runs on the task of the API calls. */
    if (httpd_req_async_handler_begin(req, &job->req) != ESP_OK) {
        free_job(job);
        return ESP_ERR_NO_MEM;
    }
    bool queued = xQueueSend(s_queue, &job, 0) == pdTRUE;
    if (queued && !ensure_task()) {
        /* No task runs, so the queue holds this job only. */
        api_job_t *unstarted = NULL;
        (void)xQueueReceive(s_queue, &unstarted, 0);
        queued = false;
    }
    if (!queued) {
        error = make_error(503, -32603,
                           "The JetKVM is busy with other API calls. Try again.");
        api_send_error(job->req, NULL, &error, NULL);
        (void)httpd_req_async_handler_complete(job->req);
        free_job(job);
    }
    return ESP_OK;
}

esp_err_t api_server_register(httpd_handle_t server)
{
    esp_err_t err = jetkvm_api_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "API access unavailable: %s", esp_err_to_name(err));
        return ESP_OK;
    }
    if (!s_queue) {
        s_queue = xQueueCreate(API_QUEUE_LENGTH, sizeof(api_job_t *));
        if (!s_queue) {
            ESP_LOGE(TAG, "API access unavailable: no memory for its queue");
            return ESP_OK;
        }
    }
    jetkvm_api_set_state_listener(api_state_changed);
    const httpd_uri_t routes[] = {
        { .uri = "/api/rpc", .method = HTTP_POST, .handler = api_handler,
          .user_ctx = (void *)(uintptr_t)API_ROUTE_RPC },
        { .uri = "/api/screenshot", .method = HTTP_GET, .handler = api_handler,
          .user_ctx = (void *)(uintptr_t)API_ROUTE_SCREENSHOT },
        { .uri = "/api/mcp", .method = HTTP_POST, .handler = api_handler,
          .user_ctx = (void *)(uintptr_t)API_ROUTE_MCP },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
