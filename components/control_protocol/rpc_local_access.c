#include "control_protocol_internal.h"
#include <stdlib.h>

jetkvm_local_access_context_t s_default_local_access;
void jetkvm_control_set_default_local_access_context(const jetkvm_local_access_context_t *context)
{
    s_default_local_access = context ? *context : (jetkvm_local_access_context_t){0};
}

static bool local_access_on(void)
{
    return !s_default_local_access.get || s_default_local_access.get(s_default_local_access.ctx);
}

static bool tailscale_counts(const jetkvm_control_context_t *context)
{
    const jetkvm_tailscale_context_t *ts = tailscale_context(context);
    jetkvm_tailscale_status_t *status = ts->get_status ? calloc(1, sizeof(*status)) : NULL;
    bool counts = status && ts->get_status(status, ts->ctx) && status->enabled &&
        status->running && status->ipv4[0];
    free(status);
    return counts;
}

static bool cloud_counts(void)
{
    return s_default_local_access.cloud_connected &&
        s_default_local_access.cloud_connected(s_default_local_access.ctx);
}

bool local_access_refuses_removal(const jetkvm_control_context_t *context, remote_way_t way,
                                  rpc_dispatch_result_t *dispatch)
{
    if (local_access_on()) return false;
    bool other = way == REMOTE_WAY_TAILSCALE ? cloud_counts() : tailscale_counts(context);
    if (other) return false;
    return set_invalid_hid_params(dispatch,
        "Turn on local network access first: this is the last remote way in");
}

static bool missing(rpc_dispatch_result_t *dispatch)
{
    if (s_default_local_access.get && s_default_local_access.set) return false;
    dispatch->error_code = -32601;
    dispatch->error_message = "Method not found";
    return true;
}

static bool result(const jetkvm_control_context_t *context, rpc_dispatch_result_t *dispatch)
{
    cJSON *object = cJSON_CreateObject();
    if (!object || !cJSON_AddBoolToObject(object, "enabled", local_access_on()) ||
        !cJSON_AddBoolToObject(object, "remoteSession", context && context->session_remote)) {
        cJSON_Delete(object);
        return false;
    }
    dispatch->result = object;
    return true;
}

bool rpc_get_local_access(const jetkvm_control_context_t *context, const cJSON *params,
                          rpc_dispatch_result_t *dispatch)
{
    if (missing(dispatch) || !require_no_rpc_params(params, dispatch)) return true;
    return result(context, dispatch);
}

bool rpc_set_local_access(const jetkvm_control_context_t *context, const cJSON *params,
                          rpc_dispatch_result_t *dispatch)
{
    if (missing(dispatch)) return true;
    const cJSON *enabled = rpc_param(params, "enabled");
    if (!cJSON_IsObject(params) || cJSON_GetArraySize(params) != 1 || !cJSON_IsBool(enabled))
        return set_invalid_hid_params(dispatch, "Expected enabled boolean");
    if (cJSON_IsFalse(enabled)) {
        if (!(context && context->session_remote))
            return set_invalid_hid_params(dispatch,
                "Open the web interface through Tailscale or JetKVM Cloud to turn this off");
        if (!tailscale_counts(context) && !cloud_counts())
            return set_invalid_hid_params(dispatch, "Connect Tailscale or JetKVM Cloud first");
    }
    const char *error = s_default_local_access.set(cJSON_IsTrue(enabled), s_default_local_access.ctx);
    if (error) return set_hid_unavailable(dispatch, error);
    return result(context, dispatch);
}
