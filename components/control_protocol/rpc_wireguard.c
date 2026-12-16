#include "control_protocol_internal.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static bool missing(rpc_dispatch_result_t *dispatch)
{
    if (s_default_wireguard.get_settings && s_default_wireguard.set_settings &&
        s_default_wireguard.get_status && s_default_wireguard.parse_config) return false;
    dispatch->error_code = -32601;
    dispatch->error_message = "Method not found";
    return true;
}

/* An enable counts itself before it reads the other VPN's settings: of two
 * enables at the same time, at least one sees the other. */
static atomic_uint s_enabling_wireguard, s_enabling_tailscale;

const char *wireguard_begin_enable(const jetkvm_control_context_t *context)
{
    atomic_fetch_add(&s_enabling_wireguard, 1);
    const jetkvm_tailscale_context_t *ts = tailscale_context(context);
    jetkvm_tailscale_config_t config = {0};
    if (!atomic_load(&s_enabling_tailscale) &&
        !(ts->get_config && (!ts->get_config(&config, ts->ctx) || config.enabled))) return NULL;
    wireguard_end_enable();
    return "Turn off Tailscale first";
}

void wireguard_end_enable(void)
{
    atomic_fetch_sub(&s_enabling_wireguard, 1);
}

const char *tailscale_begin_enable(void)
{
    atomic_fetch_add(&s_enabling_tailscale, 1);
    bool off = !atomic_load(&s_enabling_wireguard);
    if (off && s_default_wireguard.get_settings) {
        jetkvm_wireguard_config_t *config = cJSON_malloc(sizeof(*config));
        off = config && s_default_wireguard.get_settings(config, s_default_wireguard.ctx) &&
            !config->enabled;
        cJSON_free(config);
    }
    if (off) return NULL;
    tailscale_end_enable();
    return "Turn off WireGuard first";
}

void tailscale_end_enable(void)
{
    atomic_fetch_sub(&s_enabling_tailscale, 1);
}

static bool refuse(rpc_dispatch_result_t *dispatch, const char *text)
{
    snprintf(dispatch->error_storage, sizeof(dispatch->error_storage), "%s", text);
    return set_invalid_hid_params(dispatch, dispatch->error_storage);
}

static bool add_text(cJSON *object, const char *name, const char *text)
{
    return !text[0] || cJSON_AddStringToObject(object, name, text);
}

static cJSON *settings_json(const jetkvm_wireguard_config_t *config)
{
    cJSON *result = cJSON_CreateObject();
    cJSON *addresses, *peers;
    if (!result || !cJSON_AddBoolToObject(result, "enabled", config->enabled) ||
        !add_text(result, "private_key", config->private_key) ||
        !(addresses = cJSON_AddArrayToObject(result, "addresses")) ||
        (config->address[0] &&
         !cJSON_AddItemToArray(addresses, cJSON_CreateString(config->address))) ||
        (config->listen_port &&
         !cJSON_AddNumberToObject(result, "listen_port", config->listen_port)) ||
        (config->mtu && !cJSON_AddNumberToObject(result, "mtu", config->mtu)) ||
        !(peers = cJSON_AddArrayToObject(result, "peers"))) goto fail;
    for (size_t i = 0; i < config->peer_count; ++i) {
        const jetkvm_wireguard_peer_t *peer = &config->peers[i];
        cJSON *item = cJSON_CreateObject();
        if (!cJSON_AddItemToArray(peers, item)) goto fail;
        cJSON *allowed;
        if (!add_text(item, "name", peer->name) ||
            !cJSON_AddStringToObject(item, "public_key", peer->public_key) ||
            !add_text(item, "preshared_key", peer->preshared_key) ||
            !add_text(item, "endpoint", peer->endpoint) ||
            !(allowed = cJSON_AddArrayToObject(item, "allowed_ips")) ||
            !cJSON_AddNumberToObject(item, "persistent_keepalive",
                                     peer->persistent_keepalive)) goto fail;
        for (size_t j = 0; j < peer->allowed_ip_count; ++j)
            if (!cJSON_AddItemToArray(allowed, cJSON_CreateString(peer->allowed_ips[j]))) goto fail;
    }
    return result;
fail:
    cJSON_Delete(result);
    return NULL;
}

static bool read_text(const cJSON *object, const char *name, char *output, size_t capacity)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    return !item || copy_json_string(item, output, capacity, true);
}

static bool read_number(const cJSON *object, const char *name, uint16_t *output)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!item) return true;
    int64_t value;
    if (!json_integer_in_range(item, 0, UINT16_MAX, &value)) return false;
    *output = (uint16_t)value;
    return true;
}

static const char *read_settings(const cJSON *json, jetkvm_wireguard_config_t *config)
{
    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(json, "enabled");
    const cJSON *addresses = cJSON_GetObjectItemCaseSensitive(json, "addresses");
    const cJSON *peers = cJSON_GetObjectItemCaseSensitive(json, "peers");
    if (!cJSON_IsObject(json) || !cJSON_IsBool(enabled) || !cJSON_IsArray(addresses) ||
        !cJSON_IsArray(peers)) return "Expected settings with enabled, addresses and peers";
    if (cJSON_GetArraySize(addresses) > 1) return "Only one address in the VPN is supported";
    if (cJSON_GetArraySize(peers) > (int)JETKVM_WIREGUARD_PEERS_MAX)
        return "At most 8 peers are supported";
    config->enabled = cJSON_IsTrue(enabled);
    if (addresses->child &&
        !copy_json_string(addresses->child, config->address, sizeof(config->address), false))
        return "The address is not a valid IPv4 address";
    if (!read_text(json, "private_key", config->private_key, sizeof(config->private_key)))
        return "The private key is not a valid WireGuard key";
    if (!read_number(json, "listen_port", &config->listen_port))
        return "The listen port must be between 1 and 65535";
    if (!read_number(json, "mtu", &config->mtu)) return "The MTU must be between 1280 and 1500";
    for (const cJSON *item = peers->child; item; item = item->next) {
        jetkvm_wireguard_peer_t *peer = &config->peers[config->peer_count++];
        const cJSON *allowed = cJSON_GetObjectItemCaseSensitive(item, "allowed_ips");
        if (!read_text(item, "name", peer->name, sizeof(peer->name)))
            return "A peer name is longer than 64 characters";
        if (!read_text(item, "public_key", peer->public_key, sizeof(peer->public_key)) ||
            !read_text(item, "preshared_key", peer->preshared_key, sizeof(peer->preshared_key)))
            return "A peer key is not a valid WireGuard key";
        if (!read_text(item, "endpoint", peer->endpoint, sizeof(peer->endpoint)))
            return "A peer endpoint is too long";
        if (!cJSON_IsArray(allowed)) return "Expected allowed_ips for each peer";
        if (cJSON_GetArraySize(allowed) > (int)JETKVM_WIREGUARD_ALLOWED_IPS_MAX)
            return "At most 8 allowed IPs for each peer are supported";
        for (const cJSON *range = allowed->child; range; range = range->next)
            if (!copy_json_string(range, peer->allowed_ips[peer->allowed_ip_count++],
                                  sizeof(peer->allowed_ips[0]), false))
                return "An allowed IP is not a valid IPv4 range";
        if (!read_number(item, "persistent_keepalive", &peer->persistent_keepalive))
            return "The keepalive must be between 0 and 65535 seconds";
    }
    return NULL;
}

bool rpc_get_wireguard_settings(const jetkvm_control_context_t *context, const cJSON *params,
                                rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (missing(dispatch) || !require_no_rpc_params(params, dispatch)) return true;
    jetkvm_wireguard_config_t *config = cJSON_malloc(sizeof(*config));
    if (!config) return false;
    bool read = s_default_wireguard.get_settings(config, s_default_wireguard.ctx);
    if (read) dispatch->result = settings_json(config);
    cJSON_free(config);
    if (!read) return set_hid_unavailable(dispatch, "WireGuard settings unavailable");
    return dispatch->result != NULL;
}

bool rpc_set_wireguard_settings(const jetkvm_control_context_t *context, const cJSON *params,
                                rpc_dispatch_result_t *dispatch)
{
    if (missing(dispatch)) return true;
    jetkvm_wireguard_config_t *config = cJSON_malloc(sizeof(*config));
    if (!config) return false;
    memset(config, 0, sizeof(*config));
    char error[JETKVM_WIREGUARD_ERROR_CAPACITY] = "";
    const char *refused = read_settings(rpc_param(params, "settings"), config);
    bool enabling = !refused && config->enabled;
    if (enabling && (refused = wireguard_begin_enable(context))) enabling = false;
    if (!refused && !local_access_begin_removal(context, REMOTE_WAY_WIREGUARD, dispatch)) {
        if (enabling) wireguard_end_enable();
        memset(config, 0, sizeof(*config));
        cJSON_free(config);
        return true;
    }
    if (!refused) {
        if (!s_default_wireguard.set_settings(config, error, s_default_wireguard.ctx)) refused = error;
        local_access_end_removal(REMOTE_WAY_WIREGUARD);
    }
    if (enabling) wireguard_end_enable();
    memset(config, 0, sizeof(*config));
    cJSON_free(config);
    if (refused) return refuse(dispatch, refused);
    dispatch->result = cJSON_CreateNull();
    return dispatch->result != NULL;
}

bool rpc_get_wireguard_status(const jetkvm_control_context_t *context, const cJSON *params,
                              rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (missing(dispatch) || !require_no_rpc_params(params, dispatch)) return true;
    jetkvm_wireguard_status_t *status = cJSON_malloc(sizeof(*status));
    if (!status) return false;
    if (!s_default_wireguard.get_status(status, s_default_wireguard.ctx)) {
        cJSON_free(status);
        return set_hid_unavailable(dispatch, "WireGuard status unavailable");
    }
    cJSON *result = cJSON_CreateObject(), *peers = NULL;
    bool complete = result && cJSON_AddBoolToObject(result, "enabled", status->enabled) &&
        cJSON_AddBoolToObject(result, "up", status->up) &&
        add_text(result, "publicKey", status->public_key) &&
        (!status->listen_port ||
         cJSON_AddNumberToObject(result, "listenPort", status->listen_port)) &&
        add_text(result, "error", status->error) &&
        (peers = cJSON_AddArrayToObject(result, "peers"));
    for (size_t i = 0; complete && i < status->peer_count; ++i) {
        const jetkvm_wireguard_peer_status_t *peer = &status->peers[i];
        cJSON *item = cJSON_CreateObject();
        complete = cJSON_AddItemToArray(peers, item) && add_text(item, "name", peer->name) &&
            cJSON_AddStringToObject(item, "publicKey", peer->public_key) &&
            add_text(item, "endpoint", peer->endpoint) &&
            (peer->seconds_since_handshake < 0 ||
             cJSON_AddNumberToObject(item, "secondsSinceHandshake",
                                     (double)peer->seconds_since_handshake)) &&
            cJSON_AddNumberToObject(item, "rxBytes", (double)peer->rx_bytes) &&
            cJSON_AddNumberToObject(item, "txBytes", (double)peer->tx_bytes) &&
            add_text(item, "unresolvedHost", peer->unresolved_host) &&
            (!peer->unanswered || cJSON_AddBoolToObject(item, "unanswered", true));
    }
    cJSON_free(status);
    if (!complete) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

bool rpc_parse_wireguard_config(const jetkvm_control_context_t *context, const cJSON *params,
                                rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (missing(dispatch)) return true;
    const cJSON *text = rpc_param(params, "text");
    if (!cJSON_IsString(text)) return set_invalid_hid_params(dispatch, "Expected text string");
    jetkvm_wireguard_config_t *config = cJSON_malloc(sizeof(*config));
    if (!config) return false;
    char error[JETKVM_WIREGUARD_ERROR_CAPACITY] = "";
    bool ipv6_left_out = false;
    bool parsed = s_default_wireguard.parse_config(text->valuestring, config, &ipv6_left_out,
                                                   error, s_default_wireguard.ctx);
    cJSON *result = parsed ? settings_json(config) : NULL;
    memset(config, 0, sizeof(*config));
    cJSON_free(config);
    if (!parsed) return refuse(dispatch, error);
    if (!result || !cJSON_AddBoolToObject(result, "ipv6_left_out", ipv6_left_out)) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}
