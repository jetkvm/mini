#include "control_protocol_internal.h"
#include <ctype.h>
#include <string.h>

static const char DEFAULT_CONTROL_URL[] = "https://controlplane.tailscale.com";

const jetkvm_tailscale_context_t *tailscale_context(const jetkvm_control_context_t *context)
{
    return context && (context->tailscale.get_status || context->tailscale.get_config ||
        context->tailscale.set_config) ? &context->tailscale : &s_default_tailscale;
}

static bool unavailable(const jetkvm_tailscale_context_t *ts, rpc_dispatch_result_t *dispatch)
{
    if (ts->get_status && ts->get_config && ts->set_config) return false;
    dispatch->error_code = -32601;
    dispatch->error_message = "Method not found";
    return true;
}

bool rpc_get_tailscale_status(const jetkvm_control_context_t *context, const cJSON *params,
                              rpc_dispatch_result_t *dispatch)
{
    const jetkvm_tailscale_context_t *ts = tailscale_context(context);
    if (unavailable(ts, dispatch) || !require_no_rpc_params(params, dispatch)) return true;
    jetkvm_tailscale_status_t status = {0};
    if (!ts->get_status(&status, ts->ctx)) return set_hid_unavailable(dispatch, "Tailscale status unavailable");
    cJSON *result = cJSON_CreateObject();
    if (!result || !cJSON_AddBoolToObject(result, "installed", status.installed) ||
        !cJSON_AddBoolToObject(result, "running", status.running) ||
        !cJSON_AddBoolToObject(result, "configurable", true) ||
        !cJSON_AddBoolToObject(result, "enabled", status.enabled) ||
        !cJSON_AddBoolToObject(result, "authKeySet", status.auth_key_set) ||
        !cJSON_AddBoolToObject(result, "loggedIn", status.logged_in) ||
        !cJSON_AddStringToObject(result, "controlURL", status.control_url) ||
        !cJSON_AddStringToObject(result, "backendState", status.backend_state)) goto fail;
    if (status.auth_url[0] && !cJSON_AddStringToObject(result, "authURL", status.auth_url)) goto fail;
    if (status.health[0]) {
        cJSON *health = cJSON_AddArrayToObject(result, "health");
        if (!health || !cJSON_AddItemToArray(health, cJSON_CreateString(status.health))) goto fail;
    }
    if (status.ipv4[0]) {
        cJSON *self = cJSON_AddObjectToObject(result, "self");
        if (!self || !cJSON_AddStringToObject(self, "hostName", status.hostname) ||
            !cJSON_AddStringToObject(self, "dnsName", status.dns_name) ||
            !cJSON_AddStringToObject(self, "os", "esp-idf") ||
            !cJSON_AddBoolToObject(self, "online", status.running)) goto fail;
        cJSON *ips = cJSON_AddArrayToObject(self, "tailscaleIPs");
        if (!ips || !cJSON_AddItemToArray(ips, cJSON_CreateString(status.ipv4))) goto fail;
    }
    dispatch->result = result;
    return true;
fail:
    cJSON_Delete(result);
    return false;
}

bool rpc_get_tailscale_config(const jetkvm_control_context_t *context, const cJSON *params,
                              rpc_dispatch_result_t *dispatch)
{
    const jetkvm_tailscale_context_t *ts = tailscale_context(context);
    if (unavailable(ts, dispatch) || !require_no_rpc_params(params, dispatch)) return true;
    jetkvm_tailscale_config_t config = {0};
    if (!ts->get_config(&config, ts->ctx)) return set_hid_unavailable(dispatch, "Tailscale settings unavailable");
    cJSON *result = cJSON_CreateObject();
    if (!result || !cJSON_AddBoolToObject(result, "enabled", config.enabled) ||
        !cJSON_AddBoolToObject(result, "authKeySet", config.auth_key[0] != '\0') ||
        !cJSON_AddStringToObject(result, "controlURL", config.control_url)) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

bool rpc_get_tailscale_control_url(const jetkvm_control_context_t *context, const cJSON *params,
                                  rpc_dispatch_result_t *dispatch)
{
    const jetkvm_tailscale_context_t *ts = tailscale_context(context);
    if (unavailable(ts, dispatch) || !require_no_rpc_params(params, dispatch)) return true;
    jetkvm_tailscale_config_t config = {0};
    if (!ts->get_config(&config, ts->ctx)) return set_hid_unavailable(dispatch, "Tailscale settings unavailable");
    dispatch->result = cJSON_CreateString(config.control_url[0] ? config.control_url :
        DEFAULT_CONTROL_URL);
    return dispatch->result != NULL;
}

static bool same_control_server(const char *a, const char *b)
{
    const char *url[2] = {a, b};
    size_t length[2];
    for (size_t i = 0; i < 2; ++i) {
        while (isspace((unsigned char)*url[i])) ++url[i];
        length[i] = strlen(url[i]);
        while (length[i] && (isspace((unsigned char)url[i][length[i] - 1]) || url[i][length[i] - 1] == '/'))
            --length[i];
        if (!length[i]) {
            url[i] = DEFAULT_CONTROL_URL;
            length[i] = strlen(url[i]);
        }
    }
    return length[0] == length[1] && strncmp(url[0], url[1], length[0]) == 0;
}

static bool update(const jetkvm_tailscale_context_t *ts,
                   const jetkvm_tailscale_config_t *config, rpc_dispatch_result_t *dispatch)
{
    const char *error = ts->set_config(config, ts->ctx);
    if (error) return set_invalid_hid_params(dispatch, error);
    dispatch->result = cJSON_CreateNull();
    return dispatch->result != NULL;
}

bool rpc_set_tailscale_control_url(const jetkvm_control_context_t *context, const cJSON *params,
                                  rpc_dispatch_result_t *dispatch)
{
    const jetkvm_tailscale_context_t *ts = tailscale_context(context);
    if (unavailable(ts, dispatch)) return true;
    jetkvm_tailscale_config_t config = {0};
    if (!ts->get_config(&config, ts->ctx)) return set_hid_unavailable(dispatch, "Tailscale settings unavailable");
    char current[JETKVM_TAILSCALE_CONTROL_URL_CAPACITY];
    memcpy(current, config.control_url, sizeof(current));
    if (!cJSON_IsObject(params) || cJSON_GetArraySize(params) != 1 ||
        !copy_json_string(rpc_param(params, "controlURL"), config.control_url,
            sizeof(config.control_url), true))
        return set_invalid_hid_params(dispatch, "Expected controlURL string");
    /* The update stores `enabled` as it was read above, so it counts as an
     * enable: WireGuard can have turned on since. */
    const char *blocked = config.enabled ? tailscale_begin_enable() : NULL;
    if (blocked) return set_invalid_hid_params(dispatch, blocked);
    bool answered = true;
    if (same_control_server(config.control_url, current)) {
        answered = update(ts, &config, dispatch);
    } else if (local_access_begin_removal(context, REMOTE_WAY_TAILSCALE, dispatch)) {
        answered = update(ts, &config, dispatch);
        local_access_end_removal(REMOTE_WAY_TAILSCALE);
    }
    if (config.enabled) tailscale_end_enable();
    return answered;
}

bool rpc_set_tailscale_config(const jetkvm_control_context_t *context, const cJSON *params,
                             rpc_dispatch_result_t *dispatch)
{
    const jetkvm_tailscale_context_t *ts = tailscale_context(context);
    if (unavailable(ts, dispatch)) return true;
    jetkvm_tailscale_config_t config = {0};
    if (!ts->get_config(&config, ts->ctx)) return set_hid_unavailable(dispatch, "Tailscale settings unavailable");
    const cJSON *enabled = rpc_param(params, "enabled"), *key = rpc_param(params, "authKey");
    if (!cJSON_IsObject(params) || !cJSON_IsBool(enabled) ||
        cJSON_GetArraySize(params) != (key ? 2 : 1) ||
        (key && !copy_json_string(key, config.auth_key, sizeof(config.auth_key), true)))
        return set_invalid_hid_params(dispatch, "Expected enabled boolean and optional authKey string");
    /* Enabling without a key changes nothing for a device that is in its
     * tailnet; a key enrolls it again, possibly into another tailnet. */
    const char *blocked = cJSON_IsTrue(enabled) ? tailscale_begin_enable() : NULL;
    if (blocked) return set_invalid_hid_params(dispatch, blocked);
    config.enabled = cJSON_IsTrue(enabled);
    bool answered = true;
    if (cJSON_IsTrue(enabled) && !key) {
        answered = update(ts, &config, dispatch);
    } else if (local_access_begin_removal(context, REMOTE_WAY_TAILSCALE, dispatch)) {
        answered = update(ts, &config, dispatch);
        local_access_end_removal(REMOTE_WAY_TAILSCALE);
    }
    if (cJSON_IsTrue(enabled)) tailscale_end_enable();
    return answered;
}

bool rpc_logout_tailscale(const jetkvm_control_context_t *context, const cJSON *params,
                          rpc_dispatch_result_t *dispatch)
{
    const jetkvm_tailscale_context_t *ts = tailscale_context(context);
    if (unavailable(ts, dispatch)) return true;
    if (!ts->logout) {
        dispatch->error_code = -32601;
        dispatch->error_message = "Method not found";
        return true;
    }
    if (!require_no_rpc_params(params, dispatch)) return true;
    if (!local_access_begin_removal(context, REMOTE_WAY_TAILSCALE, dispatch)) return true;
    const char *error = ts->logout(ts->ctx);
    local_access_end_removal(REMOTE_WAY_TAILSCALE);
    if (error) return set_hid_unavailable(dispatch, error);
    dispatch->result = cJSON_CreateNull();
    return dispatch->result != NULL;
}
