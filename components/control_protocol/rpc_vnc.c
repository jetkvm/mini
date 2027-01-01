#include "control_protocol_internal.h"

/* Upstream's getVNCState. The one viewer ends each browser session, so that
 * no browser can see one in the list. */
static cJSON *state_json(void)
{
    jetkvm_vnc_state_t state = {0};
    s_default_vnc.get_state(&state, s_default_vnc.ctx);
    cJSON *result = cJSON_CreateObject();
    if (cJSON_AddBoolToObject(result, "enabled", state.enabled) &&
        cJSON_AddNumberToObject(result, "port", state.port) &&
        cJSON_AddBoolToObject(result, "vncPassword", state.password_set) &&
        cJSON_AddNumberToObject(result, "maxViewers", 1) &&
        cJSON_AddArrayToObject(result, "viewers") &&
        (!state.error || cJSON_AddStringToObject(result, "error", state.error))) {
        return result;
    }
    cJSON_Delete(result);
    return NULL;
}

static bool vnc_missing(rpc_dispatch_result_t *dispatch)
{
    if (s_default_vnc.get_state && s_default_vnc.set_enabled && s_default_vnc.set_password) {
        return false;
    }
    dispatch->error_code = -32601;
    dispatch->error_message = "Method not found";
    return true;
}

static bool finish_change(const char *error, rpc_dispatch_result_t *dispatch)
{
    if (error) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = error;
        return true;
    }
    dispatch->result = state_json();
    return dispatch->result != NULL;
}

static bool invalid_params(rpc_dispatch_result_t *dispatch)
{
    dispatch->error_code = -32602;
    dispatch->error_message = "Invalid params";
    return true;
}

bool rpc_get_vnc_state(const jetkvm_control_context_t *context, const cJSON *params,
                       rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (vnc_missing(dispatch) || !require_no_rpc_params(params, dispatch)) {
        return true;
    }
    return finish_change(NULL, dispatch);
}

bool rpc_set_vnc_enabled(const jetkvm_control_context_t *context, const cJSON *params,
                         rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (vnc_missing(dispatch)) {
        return true;
    }
    const cJSON *enabled = rpc_param(params, "enabled");
    if (!cJSON_IsBool(enabled)) {
        return invalid_params(dispatch);
    }
    return finish_change(s_default_vnc.set_enabled(cJSON_IsTrue(enabled), s_default_vnc.ctx),
                         dispatch);
}

bool rpc_set_vnc_password(const jetkvm_control_context_t *context, const cJSON *params,
                          rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (vnc_missing(dispatch)) {
        return true;
    }
    const cJSON *password = rpc_param(params, "password");
    if (!cJSON_IsString(password)) {
        return invalid_params(dispatch);
    }
    return finish_change(s_default_vnc.set_password(password->valuestring, s_default_vnc.ctx),
                         dispatch);
}
