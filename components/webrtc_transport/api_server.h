/* Component-private: the HTTP API for AI agents and scripts (JetKVM's
 * api_http.go, api_mcp.go and screenshot.go). A request carries an API token;
 * it has no session and no login. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "jetkvm_api.h"
#include "jetkvm_control.h"
#include "jetkvm_video.h"
#include "rpc_worker.h"

/* The longest request body. The longest method input is a saved macro list
 * of about 100 KiB, which only the web UI sends. */
#define API_BODY_MAX (64U * 1024U)

typedef struct {
    /* A method asked for a restart. It runs after the HTTP response. */
    bool restart;
    bool input_dropped;
    bool macro_busy;
    /* The macro that runKeyboardMacro started, 0 without one, and the time
     * that its steps take. */
    uint32_t macro_run;
    uint32_t macro_ms;
} api_rpc_effects_t;

typedef struct {
    jetkvm_api_identity_t identity;
    api_rpc_effects_t effects;
    int rpc_status;
    /* JETKVM_MEMORY_RPC_SCRATCH_BYTES in PSRAM: the reply of a method that
     * runs on this task. */
    char *reply;
    /* The reply of a method that ran on an RPC worker, and what it left to
     * do after the HTTP response. */
    rpc_worker_reply_t worker;
    bool worker_held;
} api_call_t;

esp_err_t api_server_register(httpd_handle_t server);

/* One JSON-RPC request with the control context of an API token, on the
 * caller's task. In webrtc_data_channels.c, next to the context of a
 * session. */
jetkvm_control_result_t webrtc_api_rpc_dispatch(
    const uint8_t *input, size_t size, char *output,
    size_t capacity, size_t *written, api_rpc_effects_t *effects);

/* false with the error when the token may not call the method now: the
 * method does not exist, the role is too low, or it sends input while
 * api_input_allowed() refuses input. */
bool api_method_allowed(const api_call_t *call, const char *method,
                        jetkvm_api_error_t *error);

/* The token has access, no person uses or holds the keyboard and mouse, and
 * no paste or macro runs. */
bool api_input_allowed(const api_call_t *call, jetkvm_api_error_t *error);

/* Waits until the token's macro `run`, whose steps take steps_ms, has ended.
 * Stops the macro when the token loses the right to send input. false with
 * the error when the macro did not run to its end. */
bool api_wait_token_macro(const api_call_t *call, uint32_t run,
                          uint32_t steps_ms, jetkvm_api_error_t *error);

/* Runs one JSON-RPC 2.0 request object with an id. The reply text stays
 * valid until the next api_rpc_run() of the call. false when the JetKVM made
 * no reply. */
bool api_rpc_run(api_call_t *call, const char *request, size_t size,
                 const char **reply, size_t *reply_size);

/* NULL with the screenshot, or why there is none, as a sentence without its
 * period. */
const char *api_screenshot(const jetkvm_video_screenshot_request_t *request,
                           jetkvm_video_screenshot_t *screenshot);

typedef struct {
    jetkvm_api_wait_mode_t mode;
    uint32_t timeout_ms;
    uint32_t stable_ms;
    uint16_t threshold_permille;
    bool no_jpeg;
    bool check_input;
    jetkvm_video_screenshot_request_t shot;
} api_wait_options_t;

typedef enum {
    API_WAIT_OK = 0,
    API_WAIT_TIMEOUT,
    API_WAIT_AUTH_ERROR,
    API_WAIT_SCREENSHOT_ERROR,
} api_wait_outcome_t;

api_wait_outcome_t api_wait_for_screen(const api_call_t *call,
                                       const api_wait_options_t *options,
                                       jetkvm_video_screenshot_t *screenshot,
                                       uint32_t *elapsed_ms,
                                       jetkvm_api_error_t *auth_error,
                                       const char **reason);

typedef struct {
    bool keep_screenshot;
    jetkvm_video_screenshot_t screenshot;
    bool screenshot_is_region;
    jetkvm_api_screen_t screenshot_screen;
    jetkvm_api_region_t screenshot_source;
    cJSON *result;
    jetkvm_api_error_t error;
    cJSON *error_data;
} api_actions_outcome_t;

bool api_run_actions(api_call_t *call, const cJSON *params,
                     api_actions_outcome_t *outcome);

/* The line that the web UI shows while a token works. pointer and drag_from
 * may be NULL. */
void api_report_activity(const api_call_t *call, const char *action,
                         const jetkvm_api_point_t *pointer, bool click,
                         const jetkvm_api_point_t *drag_from);

/* One call of the terminal tool: sends `input` ("" for none) to the shell
 * on the connected computer, and waits for its output. true with the text,
 * which the caller frees with cJSON_free(); false with the reason. */
bool api_terminal_call(const api_call_t *call, const char *input, char **text,
                       char *error, size_t error_capacity);

void api_delay_ms(uint32_t milliseconds);

void api_set_json_headers(httpd_req_t *req, int status);
/* Sends the JSON-RPC response object and deletes it. */
void api_send_json(httpd_req_t *req, int status, cJSON *response,
                   api_call_t *call);
/* id may be NULL. */
void api_send_error(httpd_req_t *req, const cJSON *id,
                    const jetkvm_api_error_t *error, api_call_t *call);

void api_mcp_handle(api_call_t *call, httpd_req_t *req, const char *body,
                    size_t size);
