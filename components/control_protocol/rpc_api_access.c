/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

/* The web UI's side of API access (JetKVM's api_access.go): the tokens of
 * AI agents and scripts, and the control of a person. */

#include "control_protocol_internal.h"

#include <string.h>

static bool api_access_missing(const jetkvm_control_context_t *context,
                               rpc_dispatch_result_t *dispatch)
{
    const jetkvm_api_access_context_t *api = &context->api_access;
    if (api->get && api->set_enabled && api->set_mcp_enabled &&
        api->set_person_control && api->create_token && api->revoke_token) {
        return false;
    }
    dispatch->error_code = -32601;
    dispatch->error_message = "Method not found";
    return true;
}

static bool api_access_failed(rpc_dispatch_result_t *dispatch,
                              const char *reason)
{
    dispatch->error_code = -32603;
    dispatch->error_message = "Internal error";
    dispatch->error_data = reason;
    return true;
}

static bool add_time(cJSON *object, const char *name, const char *time)
{
    cJSON *item = time[0] != '\0' ? cJSON_CreateString(time) :
                                    cJSON_CreateNull();
    if (!item || !cJSON_AddItemToObject(object, name, item)) {
        cJSON_Delete(item);
        return false;
    }
    return true;
}

bool rpc_get_api_access(const jetkvm_control_context_t *context,
                        const cJSON *params, rpc_dispatch_result_t *dispatch)
{
    if (api_access_missing(context, dispatch)) return true;
    if (!require_no_rpc_params(params, dispatch)) return true;
    jetkvm_control_api_access_t *state = cJSON_malloc(sizeof(*state));
    if (!state) return false;
    memset(state, 0, sizeof(*state));
    if (!context->api_access.get(state, context->api_access.ctx)) {
        cJSON_free(state);
        return api_access_failed(dispatch, "no memory");
    }

    cJSON *result = cJSON_CreateObject();
    cJSON *tokens = result ? cJSON_AddArrayToObject(result, "tokens") : NULL;
    bool built = tokens &&
        cJSON_AddBoolToObject(result, "enabled", state->enabled) &&
        cJSON_AddBoolToObject(result, "mcpEnabled", state->mcp_enabled) &&
        cJSON_AddBoolToObject(result, "personControl", state->person_control);
    for (size_t i = 0; built && i < state->count &&
                       i < JETKVM_CONTROL_API_TOKEN_MAX; ++i) {
        const jetkvm_control_api_token_t *token = &state->tokens[i];
        cJSON *item = cJSON_CreateObject();
        built = item && cJSON_AddStringToObject(item, "id", token->id) &&
            cJSON_AddStringToObject(item, "name", token->name) &&
            cJSON_AddStringToObject(item, "role", token->role) &&
            cJSON_AddStringToObject(item, "client", token->client) &&
            add_time(item, "lastUsedAt", token->last_used_at) &&
            add_time(item, "expiresAt", token->expires_at);
        if (!built || !cJSON_AddItemToArray(tokens, item)) {
            cJSON_Delete(item);
            built = false;
        }
    }
    cJSON_free(state);
    if (!built) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

static bool only_bool_param(const cJSON *params, const char *name,
                            bool *value, rpc_dispatch_result_t *dispatch)
{
    const cJSON *item = rpc_param(params, name);
    if (!cJSON_IsBool(item) || params->child != item || item->next) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        return false;
    }
    *value = cJSON_IsTrue(item);
    return true;
}

static bool set_access_enabled(const jetkvm_control_context_t *context,
                               const cJSON *params,
                               rpc_dispatch_result_t *dispatch,
                               const char *(*setter)(bool, void *))
{
    bool enabled = false;
    if (api_access_missing(context, dispatch)) return true;
    if (!only_bool_param(params, "enabled", &enabled, dispatch)) return true;
    const char *error = setter(enabled, context->api_access.ctx);
    if (error) return api_access_failed(dispatch, error);
    dispatch->result = cJSON_CreateNull();
    return dispatch->result != NULL;
}

bool rpc_set_api_access_enabled(const jetkvm_control_context_t *context,
                                const cJSON *params,
                                rpc_dispatch_result_t *dispatch)
{
    return set_access_enabled(context, params, dispatch,
                              context->api_access.set_enabled);
}

bool rpc_set_mcp_enabled(const jetkvm_control_context_t *context,
                         const cJSON *params, rpc_dispatch_result_t *dispatch)
{
    return set_access_enabled(context, params, dispatch,
                              context->api_access.set_mcp_enabled);
}

bool rpc_set_person_control(const jetkvm_control_context_t *context,
                            const cJSON *params,
                            rpc_dispatch_result_t *dispatch)
{
    bool held = false;
    if (api_access_missing(context, dispatch)) return true;
    if (!only_bool_param(params, "held", &held, dispatch)) return true;
    if (!context->api_access.set_person_control(held,
                                                context->api_access.ctx)) {
        return api_access_failed(
            dispatch, "this session does not have the keyboard and mouse");
    }
    dispatch->result = cJSON_CreateNull();
    return dispatch->result != NULL;
}

bool rpc_create_api_token(const jetkvm_control_context_t *context,
                          const cJSON *params,
                          rpc_dispatch_result_t *dispatch)
{
    if (api_access_missing(context, dispatch)) return true;
    const cJSON *name = rpc_param(params, "name");
    const cJSON *role = rpc_param(params, "role");
    const cJSON *client = rpc_param(params, "client");
    const cJSON *days = rpc_param(params, "expiresInDays");
    int64_t expires_in_days = 0;
    if (!cJSON_IsString(name) || !cJSON_IsString(role) ||
        (client && !cJSON_IsString(client)) ||
        (days && !cJSON_IsNull(days) &&
         !json_integer_in_range(days, INT32_MIN, INT32_MAX,
                                &expires_in_days))) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data =
            "name and role must be strings; client, a string, and "
            "expiresInDays, a whole number, are optional";
        return true;
    }
    char id[JETKVM_CONTROL_API_TOKEN_ID_CAPACITY] = "";
    char token[JETKVM_CONTROL_API_TOKEN_SECRET_CAPACITY] = "";
    const char *error = context->api_access.create_token(
        name->valuestring, role->valuestring,
        client ? client->valuestring : "", (int)expires_in_days, id, token,
        context->api_access.ctx);
    if (error) return api_access_failed(dispatch, error);
    cJSON *result = cJSON_CreateObject();
    bool built = result && cJSON_AddStringToObject(result, "id", id) &&
                 cJSON_AddStringToObject(result, "token", token);
    memset(token, 0, sizeof(token));
    if (!built) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

bool rpc_revoke_api_token(const jetkvm_control_context_t *context,
                          const cJSON *params,
                          rpc_dispatch_result_t *dispatch)
{
    if (api_access_missing(context, dispatch)) return true;
    const cJSON *id = rpc_param(params, "id");
    if (!cJSON_IsString(id) || params->child != id || id->next) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        return true;
    }
    const char *error = context->api_access.revoke_token(
        id->valuestring, context->api_access.ctx);
    if (error) return api_access_failed(dispatch, error);
    dispatch->result = cJSON_CreateNull();
    return dispatch->result != NULL;
}
