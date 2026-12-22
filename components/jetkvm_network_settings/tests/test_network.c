#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "jetkvm_network_settings.h"

static jetkvm_network_settings_t saved;
static unsigned writes, renewals;
static const char *save_error;
static const char *concurrent_range;
static bool get(jetkvm_network_settings_t *settings, void *ctx)
{
    (void)ctx; *settings = saved; return true;
}
static const char *set(const jetkvm_network_settings_t *requested, bool udp_range_present, void *ctx)
{
    (void)ctx;
    /* As jetkvm_network_settings_set: an empty hostname saves the default. */
    jetkvm_network_settings_t settings = *requested;
    if (concurrent_range) {
        snprintf(saved.webrtc_udp_port_range, sizeof(saved.webrtc_udp_port_range), "%s", concurrent_range);
        concurrent_range = NULL;
    }
    if (!udp_range_present)
        memcpy(settings.webrtc_udp_port_range, saved.webrtc_udp_port_range,
               sizeof(settings.webrtc_udp_port_range));
    (void)jetkvm_network_settings_fill_hostname(&settings, "e8f60a01b2cf");
    const char *error = jetkvm_network_settings_validate(&settings);
    if (error) return error;
    if (save_error) return save_error;
    saved = settings; ++writes; return NULL;
}
static const char *renew(void *ctx)
{
    (void)ctx;
    if (!saved.dhcp) return "DHCP disabled";
    ++renewals; return NULL;
}
static cJSON *rpc(jetkvm_control_context_t *context, const char *method, const cJSON *params)
{
    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "jsonrpc", "2.0");
    cJSON_AddStringToObject(request, "method", method);
    cJSON_AddNumberToObject(request, "id", 1);
    if (params) cJSON_AddItemToObject(request, "params", cJSON_Duplicate(params, true));
    char *input = cJSON_PrintUnformatted(request);
    char output[2048]; size_t size;
    assert(jetkvm_control_handle_rpc_with_context(context, (const uint8_t *)input,
        strlen(input), output, sizeof(output), &size) == JETKVM_CONTROL_RESPONSE_READY);
    cJSON_free(input); cJSON_Delete(request);
    cJSON *reply = cJSON_Parse(output); assert(reply); return reply;
}
static bool submit(jetkvm_control_context_t *context, cJSON *settings)
{
    cJSON *params = cJSON_CreateObject();
    cJSON_AddItemToObject(params, "settings", cJSON_Duplicate(settings, true));
    cJSON *reply = rpc(context, "setNetworkSettings", params);
    bool accepted = cJSON_HasObjectItem(reply, "result");
    cJSON_Delete(reply); cJSON_Delete(params); return accepted;
}
static void replace(cJSON *object, const char *key, const char *value)
{
    cJSON_DeleteItemFromObjectCaseSensitive(object, key);
    cJSON_AddStringToObject(object, key, value);
}
static void test_lease_clock(void)
{
    jetkvm_network_lease_clock_t clock = {0};
    const int64_t wall = 1800000000;
    assert(jetkvm_network_lease_expiry(&clock, 86400, false, 1, 0, wall) == wall + 86400);
    assert(jetkvm_network_lease_expiry(&clock, 86400, false, 1, 1000000, wall + 1) == wall + 86400);
    /* Browser absent through automatic renewal: same XID, new age greater
     * than the last observed zero age. Renewal flag is deliberately false. */
    assert(jetkvm_network_lease_expiry(&clock, 80000, false, 1, 50000000000LL, wall + 50000) == wall + 130000);
    assert(jetkvm_network_lease_expiry(&clock, 86400, true, 1, 50001000000LL, wall + 50001) == wall + 136401);
    assert(jetkvm_network_lease_expiry(&clock, 86400, false, 1, 50002000000LL, wall + 50102) == wall + 136501);
    memset(&clock, 0, sizeof(clock));
    assert(jetkvm_network_lease_expiry(&clock, 30, false, 1, 0, wall) == wall + 30);
    assert(jetkvm_network_lease_expiry(&clock, 20, false, 1, 40000000, wall + 40) == wall + 60);
    memset(&clock, 0, sizeof(clock));
    assert(jetkvm_network_lease_expiry(&clock, 300, false, 1, 0, 0) == 0);
    assert(jetkvm_network_lease_expiry(&clock, 300, false, 1, 1000000, wall) == wall + 299);
}

static void lease_option(jetkvm_network_lease_reply_t *reply, const void *client, uint32_t xid,
                         uint8_t option, const char *value)
{
    jetkvm_network_lease_reply_option(reply, client, xid, option, (const uint8_t *)value, strlen(value));
}
static void test_lease_reply_names(void)
{
    static jetkvm_network_lease_reply_t reply;
    int client = 0, other = 0;
    char host[JETKVM_NETWORK_LEASE_NAME_CAPACITY], domain[JETKVM_NETWORK_LEASE_NAME_CAPACITY];
    assert(!jetkvm_network_lease_reply_take(&reply, &client, 7, host, domain) && !host[0] && !domain[0]);
    lease_option(&reply, &client, 7, 12, "rack2");
    lease_option(&reply, &client, 7, 15, "wl.lan");
    assert(jetkvm_network_lease_reply_take(&reply, &client, 7, host, domain));
    assert(!strcmp(host, "rack2") && !strcmp(domain, "wl.lan"));
    /* lwIP renews with the transaction ID of the first request. */
    lease_option(&reply, &client, 7, 12, "rack2");
    lease_option(&reply, &client, 7, 15, "wl.lan");
    assert(jetkvm_network_lease_reply_take(&reply, &client, 7, host, domain));
    assert(!strcmp(host, "rack2") && !strcmp(domain, "wl.lan"));
    lease_option(&reply, &client, 7, 12, "rack3");
    assert(jetkvm_network_lease_reply_take(&reply, &client, 7, host, domain));
    assert(!strcmp(host, "rack3") && !domain[0]);
    assert(!jetkvm_network_lease_reply_take(&reply, &client, 7, host, domain) && !host[0] && !domain[0]);
    lease_option(&reply, &client, 7, 12, "rack2");
    assert(!jetkvm_network_lease_reply_take(&reply, &client, 8, host, domain) && !host[0] && !domain[0]);
    lease_option(&reply, &client, 7, 12, "rack2");
    assert(!jetkvm_network_lease_reply_take(&reply, &other, 7, host, domain));
    lease_option(&reply, &client, 7, 12, "rack2");
    assert(!jetkvm_network_lease_reply_take(&reply, NULL, 7, host, domain));
    lease_option(&reply, &client, 8, 15, "wl.lan");
    lease_option(&reply, &client, 9, 12, "rack2");
    assert(jetkvm_network_lease_reply_take(&reply, &client, 9, host, domain));
    assert(!strcmp(host, "rack2") && !domain[0]);
    lease_option(&reply, &client, 9, 12, "rack2");
    lease_option(&reply, &other, 9, 15, "other.lan");
    assert(!jetkvm_network_lease_reply_take(&reply, &client, 9, host, domain));
    lease_option(&reply, &client, 10, 12, "rack2");
    lease_option(&reply, &client, 10, 12, "evil");
    lease_option(&reply, &client, 10, 15, "wl.lan");
    assert(jetkvm_network_lease_reply_take(&reply, &client, 10, host, domain));
    assert(!host[0] && !strcmp(domain, "wl.lan"));
    lease_option(&reply, &client, 10, 15, "wl.lan");
    lease_option(&reply, &client, 10, 15, "wl.lan");
    assert(!jetkvm_network_lease_reply_take(&reply, &client, 10, host, domain));
    jetkvm_network_lease_reply_option(&reply, &client, 11, 12, (const uint8_t *)"rack\0.evil", 10);
    lease_option(&reply, &client, 11, 15, "");
    assert(!jetkvm_network_lease_reply_take(&reply, &client, 11, host, domain));
    jetkvm_network_lease_reply_option(&reply, &client, 16, 15, (const uint8_t *)"wl.lan\0\0", 8);
    jetkvm_network_lease_reply_option(&reply, &client, 16, 12, (const uint8_t *)"\0", 1);
    assert(jetkvm_network_lease_reply_take(&reply, &client, 16, host, domain));
    assert(!host[0] && !strcmp(domain, "wl.lan"));
    uint8_t raw[255];
    memset(raw, 'a', sizeof(raw));
    jetkvm_network_lease_reply_option(&reply, &client, 12, 12, raw, JETKVM_NETWORK_LEASE_NAME_CAPACITY - 1);
    jetkvm_network_lease_reply_option(&reply, &client, 12, 15, raw, JETKVM_NETWORK_LEASE_NAME_CAPACITY);
    assert(jetkvm_network_lease_reply_take(&reply, &client, 12, host, domain));
    assert(strlen(host) == JETKVM_NETWORK_LEASE_NAME_CAPACITY - 1 && !domain[0]);
    jetkvm_network_lease_reply_option(&reply, &client, 13, 12, raw, sizeof(raw));
    assert(!jetkvm_network_lease_reply_take(&reply, &client, 13, host, domain));
    jetkvm_network_lease_reply_option(&reply, &client, 14, 12, raw, 0);
    assert(!jetkvm_network_lease_reply_take(&reply, &client, 14, host, domain));
    lease_option(&reply, &client, 15, 12, "rack2");
    lease_option(&reply, &client, 15, 81, "evil");
    assert(jetkvm_network_lease_reply_take(&reply, &client, 15, host, domain) && !strcmp(host, "rack2"));
}
static void test_dhcp_inactive_fields_and_hostname(void)
{
    jetkvm_control_context_t context = {
        .get_network_settings = get, .set_network_settings = set,
    };
    save_error = NULL;
    jetkvm_network_settings_defaults(&saved, "e8f60a01b2cf");
    cJSON *settings = cJSON_CreateObject();
    cJSON_AddStringToObject(settings, "hostname", "mini-dhcp");
    cJSON_AddStringToObject(settings, "ipv4_mode", "dhcp");
    cJSON *ipv4 = cJSON_AddObjectToObject(settings, "ipv4_static");
    cJSON_AddStringToObject(ipv4, "address", "192.168.1.44");
    cJSON_AddStringToObject(ipv4, "gateway", "192.168.2.1");
    cJSON_AddArrayToObject(ipv4, "dns");
    const char *masks[] = {"255.255.255.254", "255.255.255.255", "255.255.255.0"};
    for (size_t i = 0; i < sizeof(masks) / sizeof(masks[0]); ++i) {
        replace(ipv4, "netmask", masks[i]);
        assert(submit(&context, settings));
        assert(saved.dhcp && !saved.address[0] && !saved.netmask[0] && !saved.gateway[0]);
        replace(settings, "ipv4_mode", "static");
        unsigned before = writes;
        assert(!submit(&context, settings) && writes == before);
        replace(settings, "ipv4_mode", "dhcp");
    }
    /* Disabled form fields must not affect a DHCP hostname save. */
    cJSON *dns = cJSON_GetObjectItemCaseSensitive(ipv4, "dns");
    for (int i = 0; i < 4; ++i) cJSON_AddItemToArray(dns, cJSON_CreateString("stale-field"));
    assert(submit(&context, settings) && !saved.dns[0][0]);
    char hostname[33];
    memset(hostname, 'a', 31); hostname[31] = 0;
    replace(settings, "hostname", hostname);
    assert(submit(&context, settings) && strlen(saved.hostname) == 31);
    hostname[31] = 'a'; hostname[32] = 0;
    replace(settings, "hostname", hostname);
    unsigned before = writes;
    assert(!submit(&context, settings) && writes == before && strlen(saved.hostname) == 31);
    /* A cleared hostname field saves the default name, and the reply
     * carries the saved settings. */
    replace(settings, "hostname", "");
    cJSON *params = cJSON_CreateObject();
    cJSON_AddItemToObject(params, "settings", cJSON_Duplicate(settings, true));
    cJSON *reply = rpc(&context, "setNetworkSettings", params);
    cJSON *result = cJSON_GetObjectItemCaseSensitive(reply, "result");
    assert(result && !strcmp(cJSON_GetObjectItemCaseSensitive(result, "hostname")->valuestring,
                             "jetkvm-e8f60a01b2cf"));
    assert(!strcmp(saved.hostname, "jetkvm-e8f60a01b2cf") && writes == before + 1);
    cJSON_Delete(reply); cJSON_Delete(params);
    cJSON_Delete(settings);

    /* Older DHCP records may include lease-derived static fields. */
    strcpy(saved.address, "192.168.1.44"); strcpy(saved.netmask, "255.255.255.255");
    strcpy(saved.gateway, "192.168.2.1");
    assert(!jetkvm_network_settings_validate(&saved));
    saved.dhcp = false; assert(jetkvm_network_settings_validate(&saved));
    saved.dhcp = true; memset(saved.dns[0], 'x', sizeof(saved.dns[0]));
    assert(jetkvm_network_settings_validate(&saved));
}

static const char *submit_error(jetkvm_control_context_t *context, cJSON *settings, const char **data)
{
    static char message[128], field[64];
    cJSON *params = cJSON_CreateObject();
    cJSON_AddItemToObject(params, "settings", cJSON_Duplicate(settings, true));
    cJSON *reply = rpc(context, "setNetworkSettings", params);
    const cJSON *error = cJSON_GetObjectItemCaseSensitive(reply, "error");
    message[0] = field[0] = 0;
    if (cJSON_IsObject(error)) {
        snprintf(message, sizeof(message), "%s", cJSON_GetObjectItemCaseSensitive(error, "message")->valuestring);
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(error, "data");
        if (cJSON_IsString(value)) snprintf(field, sizeof(field), "%s", value->valuestring);
    }
    cJSON_Delete(reply); cJSON_Delete(params);
    if (data) *data = field;
    return message[0] ? message : NULL;
}

/* The upstream form submits every time-sync field; the Mini keeps NTP only. */
static void test_time_sync_settings(void)
{
    jetkvm_control_context_t context = {
        .get_network_settings = get, .set_network_settings = set,
    };
    save_error = NULL;
    jetkvm_network_settings_defaults(&saved, "e8f60a01b2cf");
    cJSON *reply = rpc(&context, "getNetworkSettings", NULL);
    cJSON *settings = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(reply, "result"), true);
    cJSON_Delete(reply);
    assert(!strcmp(cJSON_GetObjectItemCaseSensitive(settings, "time_sync_mode")->valuestring, "ntp_only"));
    assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(settings, "time_sync_ntp_servers")));
    assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(settings, "time_sync_disable_fallback")));
    unsigned before = writes;
    /* Round trip of the reported settings changes nothing. */
    assert(submit(&context, settings) && writes == before + 1 && !saved.time_sync_custom);

    /* The e2e reset step: mode ntp_only with empty lists and fallback disabled. */
    cJSON_AddArrayToObject(settings, "time_sync_http_urls");
    cJSON_DeleteItemFromObjectCaseSensitive(settings, "time_sync_disable_fallback");
    cJSON_AddBoolToObject(settings, "time_sync_disable_fallback", true);
    assert(submit(&context, settings) && saved.time_sync_disable_fallback && !saved.time_sync_custom);

    /* Custom mode with one filled row and the form's blank rows. */
    replace(settings, "time_sync_mode", "custom");
    cJSON *servers = cJSON_GetObjectItemCaseSensitive(settings, "time_sync_ntp_servers");
    cJSON_AddItemToArray(servers, cJSON_CreateString(""));
    cJSON_AddItemToArray(servers, cJSON_CreateString("192.168.1.135"));
    cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(settings, "time_sync_http_urls"), cJSON_CreateString(""));
    assert(submit(&context, settings));
    assert(saved.time_sync_custom && !strcmp(saved.time_sync_ntp_servers[0], "192.168.1.135") &&
           !saved.time_sync_ntp_servers[1][0]);
    reply = rpc(&context, "getNetworkSettings", NULL);
    cJSON *reported = cJSON_GetObjectItemCaseSensitive(reply, "result");
    assert(!strcmp(cJSON_GetObjectItemCaseSensitive(reported, "time_sync_mode")->valuestring, "custom"));
    cJSON *reported_servers = cJSON_GetObjectItemCaseSensitive(reported, "time_sync_ntp_servers");
    assert(cJSON_GetArraySize(reported_servers) == 1 &&
           !strcmp(cJSON_GetArrayItem(reported_servers, 0)->valuestring, "192.168.1.135"));
    assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reported, "time_sync_disable_fallback")));
    /* What getNetworkSettings reports must save back unchanged (afterEach restore). */
    before = writes;
    jetkvm_network_settings_t snapshot = saved;
    assert(submit(&context, reported) && writes == before + 1 && !memcmp(&snapshot, &saved, sizeof(saved)));
    cJSON_Delete(reply);

    /* Hostnames are accepted; anything else names the field in the error. */
    cJSON_DeleteItemFromArray(servers, 0);
    cJSON_ReplaceItemInArray(servers, 0, cJSON_CreateString("ntp.lab.test"));
    assert(submit(&context, settings) && !strcmp(saved.time_sync_ntp_servers[0], "ntp.lab.test"));
    const char *data = NULL;
    snapshot = saved; before = writes;
    const char *bad[] = {"bad host", "-ntp.test", "ntp..test", "ntp.test.", "http://ntp.test",
                         "ntp.-lab.test", "ntp-.lab.test"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        cJSON_ReplaceItemInArray(servers, 0, cJSON_CreateString(bad[i]));
        const char *message = submit_error(&context, settings, &data);
        assert(message && strstr(message, "hostname or IPv4"));
    }
    cJSON_ReplaceItemInArray(servers, 0, cJSON_CreateString("ntp.lab.test"));
    for (int i = 0; i < 3; ++i) cJSON_AddItemToArray(servers, cJSON_CreateString("10.0.0.1"));
    assert(strstr(submit_error(&context, settings, &data), "three NTP") && !strcmp(data, "time_sync_ntp_servers"));
    for (int i = 0; i < 3; ++i) cJSON_DeleteItemFromArray(servers, 1);
    assert(writes == before && !memcmp(&snapshot, &saved, sizeof(saved)));

    /* HTTP time sources and orderings are upstream-only features. */
    const char *modes[] = {"ntp_and_http", "http_only"};
    for (size_t i = 0; i < 2; ++i) {
        replace(settings, "time_sync_mode", modes[i]);
        assert(strstr(submit_error(&context, settings, &data), "not supported") && !strcmp(data, "time_sync_mode"));
    }
    replace(settings, "time_sync_mode", "never"); assert(!submit(&context, settings));
    replace(settings, "time_sync_mode", "custom");
    cJSON_ReplaceItemInArray(cJSON_GetObjectItemCaseSensitive(settings, "time_sync_http_urls"), 0,
                             cJSON_CreateString("https://time.test"));
    assert(strstr(submit_error(&context, settings, &data), "not supported") && !strcmp(data, "time_sync_http_urls"));
    cJSON_DeleteItemFromObjectCaseSensitive(settings, "time_sync_http_urls");
    cJSON *ordering = cJSON_AddArrayToObject(settings, "time_sync_ordering");
    assert(submit(&context, settings));
    cJSON_AddItemToArray(ordering, cJSON_CreateString("http"));
    assert(strstr(submit_error(&context, settings, &data), "not supported") && !strcmp(data, "time_sync_ordering"));
    cJSON_DeleteItemFromObjectCaseSensitive(settings, "time_sync_ordering");
    cJSON_AddNumberToObject(settings, "time_sync_parallel", 4);
    assert(submit(&context, settings));
    cJSON_DeleteItemFromObjectCaseSensitive(settings, "time_sync_disable_fallback");
    cJSON_AddStringToObject(settings, "time_sync_disable_fallback", "yes");
    assert(!submit(&context, settings));
    cJSON_Delete(settings);

    /* Only time-sync fields changed: no interface reconfiguration. */
    jetkvm_network_settings_t a, b;
    jetkvm_network_settings_defaults(&a, "e8f60a01b2cf"); b = a;
    b.time_sync_custom = true; strcpy(b.time_sync_ntp_servers[0], "10.0.0.1");
    assert(jetkvm_network_settings_connectivity_equal(&a, &b));
    strcpy(b.hostname, "other");
    assert(!jetkvm_network_settings_connectivity_equal(&a, &b));

    /* Persisted blobs: the pre-time-sync layout loads as public NTP. */
    jetkvm_network_settings_t loaded;
    assert(jetkvm_network_settings_from_blob(&a, JETKVM_NETWORK_SETTINGS_LEGACY_SIZE, &loaded));
    assert(!memcmp(&a, &loaded, sizeof(a)));
    b.time_sync_disable_fallback = true; strcpy(b.hostname, "esp32p4");
    assert(jetkvm_network_settings_from_blob(&b, sizeof(b), &loaded) && !memcmp(&b, &loaded, sizeof(b)));
    assert(!jetkvm_network_settings_from_blob(&b, JETKVM_NETWORK_SETTINGS_TIME_SYNC_SIZE - 1, &loaded));
    assert(!jetkvm_network_settings_from_blob(&b, JETKVM_NETWORK_SETTINGS_LEGACY_SIZE + 1, &loaded));
    ((unsigned char *)&b)[JETKVM_NETWORK_SETTINGS_LEGACY_SIZE] = 2;
    assert(!jetkvm_network_settings_from_blob(&b, sizeof(b), &loaded));
    b.time_sync_custom = true;
    memset(b.time_sync_ntp_servers[2], 'n', sizeof(b.time_sync_ntp_servers[2]));
    assert(!jetkvm_network_settings_from_blob(&b, sizeof(b), &loaded));
}

/* mdns_mode is a setting now: upstream's modes, less ipv6_only. */
static void test_mdns_mode(void)
{
    jetkvm_control_context_t context = {
        .get_network_settings = get, .set_network_settings = set,
    };
    save_error = NULL;
    jetkvm_network_settings_defaults(&saved, "e8f60a01b2cf");
    cJSON *reply = rpc(&context, "getNetworkSettings", NULL);
    cJSON *settings = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(reply, "result"), true);
    cJSON_Delete(reply);
    /* Upstream's default, and no longer a read-only field. */
    assert(!strcmp(cJSON_GetObjectItemCaseSensitive(settings, "mdns_mode")->valuestring, "auto"));
    const cJSON *field;
    cJSON_ArrayForEach(field, cJSON_GetObjectItemCaseSensitive(settings, "read_only_fields"))
        assert(strcmp(field->valuestring, "mdns_mode"));

    const struct { const char *name; uint8_t mode; } modes[] = {
        {"disabled", JETKVM_MDNS_MODE_DISABLED}, {"ipv4_only", JETKVM_MDNS_MODE_IPV4_ONLY},
        {"auto", JETKVM_MDNS_MODE_AUTO},
    };
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        replace(settings, "mdns_mode", modes[i].name);
        assert(submit(&context, settings) && saved.mdns_mode == modes[i].mode);
        reply = rpc(&context, "getNetworkSettings", NULL);
        assert(!strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(reply, "result"),
                                                       "mdns_mode")->valuestring, modes[i].name));
        cJSON_Delete(reply);
    }

    /* The Mini has no IPv6 address. */
    replace(settings, "mdns_mode", "disabled");
    assert(submit(&context, settings));
    unsigned before = writes;
    const char *data = NULL;
    replace(settings, "mdns_mode", "ipv6_only");
    assert(strstr(submit_error(&context, settings, &data), "not supported") && !strcmp(data, "mdns_mode"));
    replace(settings, "mdns_mode", "always");
    assert(!strcmp(submit_error(&context, settings, &data), "Invalid network settings"));
    cJSON_DeleteItemFromObjectCaseSensitive(settings, "mdns_mode");
    cJSON_AddNumberToObject(settings, "mdns_mode", 1);
    assert(!submit(&context, settings));
    assert(writes == before && saved.mdns_mode == JETKVM_MDNS_MODE_DISABLED);
    cJSON_Delete(settings);

    /* A change of mdns_mode alone needs no interface reconfiguration. */
    jetkvm_network_settings_t a, b, loaded;
    jetkvm_network_settings_defaults(&a, "e8f60a01b2cf");
    b = a;
    b.mdns_mode = JETKVM_MDNS_MODE_DISABLED;
    assert(jetkvm_network_settings_connectivity_equal(&a, &b));

    /* Blobs saved before mdns_mode load as auto; an unknown mode does not load. */
    _Static_assert(JETKVM_NETWORK_SETTINGS_MDNS_SIZE == JETKVM_NETWORK_SETTINGS_TIME_SYNC_SIZE + 1,
                   "mdns_mode is one byte after the time-sync fields");
    b.time_sync_custom = true;
    strcpy(b.time_sync_ntp_servers[0], "10.0.0.1");
    assert(jetkvm_network_settings_from_blob(&b, JETKVM_NETWORK_SETTINGS_TIME_SYNC_SIZE, &loaded));
    assert(loaded.mdns_mode == JETKVM_MDNS_MODE_AUTO && loaded.time_sync_custom &&
           !strcmp(loaded.time_sync_ntp_servers[0], "10.0.0.1"));
    assert(jetkvm_network_settings_from_blob(&b, sizeof(b), &loaded) &&
           loaded.mdns_mode == JETKVM_MDNS_MODE_DISABLED);
    b.mdns_mode = JETKVM_MDNS_MODE_IPV4_ONLY + 1;
    assert(!jetkvm_network_settings_from_blob(&b, sizeof(b), &loaded));

    /* The UI shows the mDNS setting for a device that reports "mdns". */
    reply = rpc(&context, "getDeviceCapabilities", NULL);
    bool reported = false;
    cJSON_ArrayForEach(field, cJSON_GetObjectItemCaseSensitive(reply, "result"))
        reported |= !strcmp(field->valuestring, "mdns");
    assert(reported);
    cJSON_Delete(reply);
}

static bool listed(const cJSON *array, const char *name)
{
    const cJSON *item;
    cJSON_ArrayForEach(item, array) if (!strcmp(item->valuestring, name)) return true;
    return false;
}
/* ipv6_mode is a setting on an interface with IPv6: "disabled", "slaac" and
 * "link_local" of upstream's modes. Without IPv6 it is a read-only "disabled". */
static void test_ipv6_mode(void)
{
    jetkvm_control_context_t context = {
        .get_network_settings = get, .set_network_settings = set, .network_ipv6 = true,
    };
    save_error = NULL;
    jetkvm_network_settings_defaults(&saved, "e8f60a01b2cf");
    assert(saved.ipv6_mode == JETKVM_IPV6_MODE_DISABLED);
    cJSON *reply = rpc(&context, "getNetworkSettings", NULL);
    cJSON *settings = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(reply, "result"), true);
    cJSON_Delete(reply);
    assert(!strcmp(cJSON_GetObjectItemCaseSensitive(settings, "ipv6_mode")->valuestring, "disabled"));
    assert(!listed(cJSON_GetObjectItemCaseSensitive(settings, "read_only_fields"), "ipv6_mode"));
    /* The other fixed fields stay read-only. */
    assert(listed(cJSON_GetObjectItemCaseSensitive(settings, "read_only_fields"), "lldp_mode"));

    const struct { const char *name; uint8_t mode; } modes[] = {
        {"slaac", JETKVM_IPV6_MODE_SLAAC}, {"link_local", JETKVM_IPV6_MODE_LINK_LOCAL},
        {"disabled", JETKVM_IPV6_MODE_DISABLED},
    };
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        replace(settings, "ipv6_mode", modes[i].name);
        assert(submit(&context, settings) && saved.ipv6_mode == modes[i].mode);
        reply = rpc(&context, "getNetworkSettings", NULL);
        assert(!strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(reply, "result"),
                                                       "ipv6_mode")->valuestring, modes[i].name));
        cJSON_Delete(reply);
    }
    /* A form that sends no mode keeps IPv6 off. */
    replace(settings, "ipv6_mode", "slaac");
    assert(submit(&context, settings));
    cJSON_DeleteItemFromObjectCaseSensitive(settings, "ipv6_mode");
    assert(submit(&context, settings) && saved.ipv6_mode == JETKVM_IPV6_MODE_DISABLED);

    /* Upstream's other modes name the field; anything else is malformed. */
    unsigned before = writes;
    const char *data = NULL;
    const char *const missing[] = {"static", "dhcpv6", "slaac_and_dhcpv6"};
    for (size_t i = 0; i < sizeof(missing) / sizeof(missing[0]); ++i) {
        replace(settings, "ipv6_mode", missing[i]);
        assert(strstr(submit_error(&context, settings, &data), "not supported") && !strcmp(data, "ipv6_mode"));
    }
    replace(settings, "ipv6_mode", "on");
    assert(!strcmp(submit_error(&context, settings, &data), "Invalid network settings"));
    cJSON_DeleteItemFromObjectCaseSensitive(settings, "ipv6_mode");
    cJSON_AddNumberToObject(settings, "ipv6_mode", 1);
    assert(!submit(&context, settings));
    assert(writes == before && saved.ipv6_mode == JETKVM_IPV6_MODE_DISABLED);

    /* The UI shows the IPv6 setting for a device that reports "ipv6". */
    reply = rpc(&context, "getDeviceCapabilities", NULL);
    assert(listed(cJSON_GetObjectItemCaseSensitive(reply, "result"), "ipv6"));
    cJSON_Delete(reply);

    /* An interface without IPv6: read-only, "disabled" only, no capability,
     * also when a mode is saved from a build that had it. */
    context.network_ipv6 = false;
    saved.ipv6_mode = JETKVM_IPV6_MODE_SLAAC;
    reply = rpc(&context, "getNetworkSettings", NULL);
    const cJSON *result = cJSON_GetObjectItemCaseSensitive(reply, "result");
    assert(!strcmp(cJSON_GetObjectItemCaseSensitive(result, "ipv6_mode")->valuestring, "disabled"));
    assert(listed(cJSON_GetObjectItemCaseSensitive(result, "read_only_fields"), "ipv6_mode"));
    cJSON_Delete(reply);
    saved.ipv6_mode = JETKVM_IPV6_MODE_DISABLED;
    before = writes;
    replace(settings, "ipv6_mode", "slaac");
    assert(strstr(submit_error(&context, settings, &data), "not supported") && !strcmp(data, "ipv6_mode"));
    replace(settings, "ipv6_mode", "disabled");
    assert(submit(&context, settings) && writes == before + 1 && saved.ipv6_mode == JETKVM_IPV6_MODE_DISABLED);
    reply = rpc(&context, "getDeviceCapabilities", NULL);
    assert(!listed(cJSON_GetObjectItemCaseSensitive(reply, "result"), "ipv6"));
    cJSON_Delete(reply);
    cJSON_Delete(settings);

    /* A change of ipv6_mode alone does not reconfigure IPv4. */
    jetkvm_network_settings_t a, b, loaded;
    jetkvm_network_settings_defaults(&a, "e8f60a01b2cf");
    b = a;
    b.ipv6_mode = JETKVM_IPV6_MODE_SLAAC;
    assert(jetkvm_network_settings_connectivity_equal(&a, &b));

    /* Blobs saved before ipv6_mode load as disabled; an unknown mode does not load. */
    _Static_assert(JETKVM_NETWORK_SETTINGS_IPV6_SIZE == JETKVM_NETWORK_SETTINGS_MDNS_SIZE + 1,
                   "ipv6_mode is the last byte of the old layout");
    b.mdns_mode = JETKVM_MDNS_MODE_IPV4_ONLY;
    assert(jetkvm_network_settings_from_blob(&b, JETKVM_NETWORK_SETTINGS_MDNS_SIZE, &loaded));
    assert(loaded.ipv6_mode == JETKVM_IPV6_MODE_DISABLED && loaded.mdns_mode == JETKVM_MDNS_MODE_IPV4_ONLY);
    assert(jetkvm_network_settings_from_blob(&b, sizeof(b), &loaded) &&
           loaded.ipv6_mode == JETKVM_IPV6_MODE_SLAAC);
    b.ipv6_mode = JETKVM_IPV6_MODE_LINK_LOCAL + 1;
    assert(!jetkvm_network_settings_from_blob(&b, sizeof(b), &loaded));

    /* The state lists the link-local address and the routed addresses. */
    context.network = (jetkvm_network_state_t){.up = true};
    reply = rpc(&context, "getNetworkState", NULL);
    result = cJSON_GetObjectItemCaseSensitive(reply, "result");
    assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(result, "ipv6_ready")));
    assert(!cJSON_GetObjectItemCaseSensitive(result, "ipv6_link_local"));
    assert(!cJSON_GetObjectItemCaseSensitive(result, "ipv6_addresses")->child);
    cJSON_Delete(reply);
    strcpy(context.network.ipv6_link_local, "fe80::32ed:a0ff:fe00:1");
    strcpy(context.network.ipv6_addresses[0], "fd00:1::32ed:a0ff:fe00:1");
    strcpy(context.network.ipv6_addresses[1], "2001:db8::32ed:a0ff:fe00:1");
    reply = rpc(&context, "getNetworkState", NULL);
    result = cJSON_GetObjectItemCaseSensitive(reply, "result");
    assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "ipv6_ready")));
    assert(!strcmp(cJSON_GetObjectItemCaseSensitive(result, "ipv6_link_local")->valuestring,
                   "fe80::32ed:a0ff:fe00:1"));
    const cJSON *addresses = cJSON_GetObjectItemCaseSensitive(result, "ipv6_addresses");
    assert(cJSON_GetArraySize(addresses) == 2);
    assert(!strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(addresses, 0), "address")->valuestring,
                   "fd00:1::32ed:a0ff:fe00:1"));
    assert(!strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(addresses, 1), "address")->valuestring,
                   "2001:db8::32ed:a0ff:fe00:1"));
    cJSON_Delete(reply);
}

static void test_default_hostname(void)
{
    jetkvm_network_settings_t settings;
    jetkvm_network_settings_defaults(&settings, "e8f60a01b2cf");
    assert(!strcmp(settings.hostname, "jetkvm-e8f60a01b2cf") && settings.dhcp);
    assert(!jetkvm_network_settings_validate(&settings));
    jetkvm_network_settings_defaults(&settings, "");
    assert(!strcmp(settings.hostname, "jetkvm"));

    /* Clearing the hostname field saves the default name; a set name stays. */
    settings.hostname[0] = '\0';
    assert(jetkvm_network_settings_fill_hostname(&settings, "e8f60a01b2cf"));
    assert(!strcmp(settings.hostname, "jetkvm-e8f60a01b2cf"));
    strcpy(settings.hostname, "mini-lab");
    assert(!jetkvm_network_settings_fill_hostname(&settings, "e8f60a01b2cf"));
    assert(!strcmp(settings.hostname, "mini-lab"));

    /* Saved settings with the old factory hostname move to the default. */
    assert(!jetkvm_network_settings_migrate_hostname(&settings, "e8f60a01b2cf"));
    assert(!strcmp(settings.hostname, "mini-lab"));
    strcpy(settings.hostname, "esp32p4");
    assert(jetkvm_network_settings_migrate_hostname(&settings, "e8f60a01b2cf"));
    assert(!strcmp(settings.hostname, "jetkvm-e8f60a01b2cf"));
}

static void test_static_network_binding(void)
{
    jetkvm_network_settings_t settings;
    jetkvm_network_settings_defaults(&settings, "e8f60a01b2cf");
    /* DHCP never applies static settings. */
    assert(!jetkvm_network_settings_static_applies(&settings, "Home", "Home"));
    settings.dhcp = false;
    /* Bound to Home: static on Home, DHCP on any other network. */
    assert(jetkvm_network_settings_static_applies(&settings, "Home", "Home"));
    assert(!jetkvm_network_settings_static_applies(&settings, "Home", "Office"));
    assert(!jetkvm_network_settings_static_applies(&settings, "Home", "home"));
    /* Unbound (Ethernet, or before an upgrade binds it) and no known network. */
    assert(jetkvm_network_settings_static_applies(&settings, "", "Office"));
    assert(jetkvm_network_settings_static_applies(&settings, "Home", NULL));
}

static void test_webrtc_udp_port_range(void)
{
    jetkvm_network_settings_defaults(&saved, "e8f60a01b2cf");
    uint16_t min, max;
    assert(jetkvm_network_settings_udp_port_range("", &min, &max) && !min && !max);
    assert(jetkvm_network_settings_udp_port_range("49152-49159", &min, &max) &&
           min == 49152 && max == 49159);
    assert(jetkvm_network_settings_udp_port_range("1024-1024", &min, &max) &&
           min == 1024 && max == 1024);
    assert(jetkvm_network_settings_udp_port_range("1024-65535", &min, &max) &&
           min == 1024 && max == 65535);
    assert(jetkvm_network_settings_udp_port_range("51820-51821", &min, &max) &&
           min == 51820 && max == 51821);
    assert(jetkvm_network_settings_udp_port_range("49152-65535", &min, &max) &&
           min == 49152 && max == 65535);
    const char *invalid[] = {"0-1", "1-10", "1023-1024", "1024-1023", "49159-49152",
                             "1024-65536", "1024", "1024-1025x", " 1024-1025", "1024-",
                             "999999-1", "-1-2", "51820-51820"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        assert(!jetkvm_network_settings_udp_port_range(invalid[i], &min, &max));

    jetkvm_control_context_t context = {
        .get_network_settings = get, .set_network_settings = set,
    };
    cJSON *reply = rpc(&context, "getNetworkSettings", NULL);
    cJSON *settings = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(reply, "result"), true);
    assert(!strcmp(cJSON_GetObjectItemCaseSensitive(settings, "webrtc_udp_port_range")->valuestring, ""));
    replace(settings, "webrtc_udp_port_range", "49152-49159");
    assert(submit(&context, settings) && !strcmp(saved.webrtc_udp_port_range, "49152-49159"));
    jetkvm_network_settings_t loaded;
    assert(jetkvm_network_settings_from_blob(&saved, sizeof(saved), &loaded) &&
           !strcmp(loaded.webrtc_udp_port_range, "49152-49159"));
    assert(jetkvm_network_settings_from_blob(&saved, JETKVM_NETWORK_SETTINGS_IPV6_SIZE, &loaded) &&
           !loaded.webrtc_udp_port_range[0]);
    assert(jetkvm_network_settings_connectivity_equal(&saved, &loaded));
    replace(settings, "webrtc_udp_port_range", "49159-49152");
    assert(!submit(&context, settings));
    replace(settings, "webrtc_udp_port_range", "1023-1024");
    assert(!submit(&context, settings));
    cJSON_DeleteItemFromObjectCaseSensitive(settings, "webrtc_udp_port_range");
    concurrent_range = "50000-50100";
    assert(submit(&context, settings) && !strcmp(saved.webrtc_udp_port_range, "50000-50100"));
    replace(settings, "webrtc_udp_port_range", "");
    assert(submit(&context, settings) && !saved.webrtc_udp_port_range[0]);
    cJSON_Delete(settings);
    cJSON_Delete(reply);
}

int main(void)
{
    test_static_network_binding();
    test_lease_clock();
    jetkvm_network_settings_defaults(&saved, "e8f60a01b2cf");
    assert(!jetkvm_network_settings_validate(&saved));
    jetkvm_control_context_t context = {
        .get_network_settings = get, .set_network_settings = set, .renew_dhcp_lease = renew,
    };
    cJSON *reply = rpc(&context, "getNetworkSettings", NULL);
    cJSON *settings = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(reply, "result"), true);
    assert(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(settings, "read_only_fields")) == 6);
    assert(submit(&context, settings)); assert(writes == 1);
    replace(settings, "hostname", "mini-lab");
    cJSON *ipv4 = cJSON_AddObjectToObject(settings, "ipv4_static");
    cJSON_AddStringToObject(ipv4, "address", "192.168.1.44");
    cJSON_AddStringToObject(ipv4, "netmask", "255.255.255.0");
    cJSON_AddStringToObject(ipv4, "gateway", "192.168.1.1");
    cJSON *dns = cJSON_AddArrayToObject(ipv4, "dns");
    cJSON_AddItemToArray(dns, cJSON_CreateString("1.1.1.1"));
    replace(settings, "ipv4_mode", "static");
    assert(submit(&context, settings)); assert(writes == 2 && !saved.dhcp);
    const char *bad_addresses[] = {"192.168.1.0", "192.168.1.255", "127.0.0.1", "256.1.1.1", "192.168.001.44", "224.1.1.1", "1.2.3", "1.2.3.4x"};
    for (size_t i = 0; i < sizeof(bad_addresses) / sizeof(bad_addresses[0]); ++i) {
        replace(ipv4, "address", bad_addresses[i]); assert(!submit(&context, settings));
    }
    replace(ipv4, "address", "192.168.1.44");
    const char *bad_masks[] = {"24", "/24", "192.168.1.0/24", "192.168.100.100/24",
        "", "abc", "255.255.255", "255.0.255.0",
        "0.0.0.0", "255.255.255.254", "255.255.255.255"};
    jetkvm_network_settings_t before = saved;
    for (size_t i = 0; i < sizeof(bad_masks) / sizeof(bad_masks[0]); ++i) {
        replace(ipv4, "netmask", bad_masks[i]);
        cJSON *mask_params = cJSON_CreateObject();
        cJSON_AddItemToObject(mask_params, "settings", cJSON_Duplicate(settings, true));
        cJSON *mask_reply = rpc(&context, "setNetworkSettings", mask_params);
        const cJSON *mask_error = cJSON_GetObjectItemCaseSensitive(mask_reply, "error");
        assert(cJSON_IsObject(mask_error));
        assert(strstr(cJSON_GetObjectItemCaseSensitive(mask_error, "message")->valuestring,
                      i < 7 ? "dotted-decimal" : "/1 to /30"));
        cJSON_Delete(mask_reply); cJSON_Delete(mask_params);
        assert(writes == 2 && memcmp(&before, &saved, sizeof(saved)) == 0);
    }
    replace(ipv4, "netmask", "255.255.255.0");
    for (unsigned i = 0; i < 3; ++i) cJSON_AddItemToArray(dns, cJSON_CreateString("8.8.8.8"));
    cJSON *too_many_params = cJSON_CreateObject();
    cJSON_AddItemToObject(too_many_params, "settings", cJSON_Duplicate(settings, true));
    cJSON *too_many = rpc(&context, "setNetworkSettings", too_many_params);
    assert(strstr(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(too_many,
        "error"), "message")->valuestring, "three DNS"));
    assert(writes == 2 && memcmp(&before, &saved, sizeof(saved)) == 0);
    cJSON_Delete(too_many); cJSON_Delete(too_many_params);
    for (unsigned i = 0; i < 3; ++i) cJSON_DeleteItemFromArray(dns, 1);
    replace(ipv4, "gateway", "192.168.2.1"); assert(!submit(&context, settings));
    replace(ipv4, "gateway", "192.168.1.1");
    replace(settings, "hostname", "-bad"); assert(!submit(&context, settings));
    replace(settings, "hostname", "abcdefghijklmnopqrstuvwxyz1234567"); assert(!submit(&context, settings));
    replace(settings, "hostname", "mini lab"); assert(!submit(&context, settings));
    replace(settings, "hostname", "mini-lab");
    replace(settings, "http_proxy", "http://proxy.test"); assert(!submit(&context, settings));
    replace(settings, "http_proxy", "");
    cJSON_AddBoolToObject(settings, "unknown", true); assert(!submit(&context, settings));
    cJSON_DeleteItemFromObjectCaseSensitive(settings, "unknown");
    cJSON *ipv6 = cJSON_AddObjectToObject(settings, "ipv6_static");
    cJSON_AddStringToObject(ipv6, "prefix", "2001:db8::1/64"); assert(!submit(&context, settings));
    replace(ipv6, "prefix", "");
    cJSON_AddStringToObject(ipv6, "gateway", ""); cJSON_AddArrayToObject(ipv6, "dns");
    assert(submit(&context, settings)); assert(writes == 3);
    save_error = "Persistence failed";
    replace(settings, "hostname", "unsaved"); assert(!submit(&context, settings));
    assert(strcmp(saved.hostname, "mini-lab") == 0 && writes == 3);
    cJSON *renew_reply = rpc(&context, "renewDHCPLease", NULL);
    assert(cJSON_HasObjectItem(renew_reply, "error") && renewals == 0); cJSON_Delete(renew_reply);
    saved.dhcp = true;
    renew_reply = rpc(&context, "renewDHCPLease", NULL);
    assert(cJSON_HasObjectItem(renew_reply, "result") && renewals == 1); cJSON_Delete(renew_reply);
    context.network.dhcp = context.network.lease_valid = context.network.ipv4_ready = true;
    strcpy(context.network.ipv4_address, "192.168.1.44");
    strcpy(context.network.lease_server, "192.168.1.1");
    context.network.lease_seconds = 3600;
    strcpy(context.network.dns_main, "1.1.1.1");
    strcpy(context.network.dns_backup, "8.8.8.8");
    strcpy(context.network.dns_fallback, "9.9.9.9");
    cJSON *state = rpc(&context, "getNetworkState", NULL);
    cJSON *lease = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(state, "result"), "dhcp_lease");
    assert(lease && cJSON_GetObjectItemCaseSensitive(lease, "lease")->valuedouble == 3600000000000.0);
    cJSON *servers = cJSON_GetObjectItemCaseSensitive(lease, "dns_servers");
    assert(cJSON_GetArraySize(servers) == 3);
    assert(!strcmp(cJSON_GetArrayItem(servers, 2)->valuestring, "9.9.9.9"));
    assert(!cJSON_HasObjectItem(lease, "lease_expiry")); /* no synchronized clock */
    cJSON_Delete(state); context.network.lease_valid = false;
    state = rpc(&context, "getNetworkState", NULL);
    assert(!cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(state, "result"), "dhcp_lease")->child);
    cJSON_Delete(state); cJSON_Delete(reply); cJSON_Delete(settings);
    memset(&saved, 0xff, sizeof(saved)); assert(jetkvm_network_settings_validate(&saved));
    test_dhcp_inactive_fields_and_hostname();
    test_lease_reply_names();
    test_default_hostname();
    test_time_sync_settings();
    test_mdns_mode();
    test_ipv6_mode();
    test_webrtc_udp_port_range();
    puts("network validation, RPC round-trip, unsupported fields, time sync, mDNS mode, IPv6 mode and lease tests passed");
}
