#include "diagnostics.h"
#include "diagnostics_zip.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "jetkvm_device_state.h"
#include "jetkvm_hid_input.h"
#include "jetkvm_memory_policy.h"
#include "jetkvm_network_settings.h"
#include "jetkvm_usb_service.h"
#include "webrtc_stats_json.h"
#include "webrtc_transport.h"
#include <string.h>

/* Explicit fields only: never dump NVS, configuration blobs, request URLs,
 * raw serial logs, TLS material or cloud credentials into a support bundle. */
static cJSON *collect(void)
{
    cJSON *root = cJSON_CreateObject();
    webrtc_transport_stats_t *video = jetkvm_memory_policy_control_alloc(sizeof(*video));
    jetkvm_usb_service_snapshot_t usb = {0};
    jetkvm_network_state_t network = {0};
    webrtc_transport_hdmi_receiver_t receiver = {0};
    char device_id[JETKVM_DEVICE_ID_CAPACITY] = {0};
    if (!root || !video || webrtc_transport_get_stats_detailed(video) != ESP_OK ||
        !webrtc_transport_get_hdmi_receiver(&receiver) ||
        jetkvm_usb_service_get_snapshot(&usb) != ESP_OK ||
        jetkvm_device_state_get_id(device_id, sizeof(device_id)) != ESP_OK) goto fail;
    jetkvm_network_snapshot(&network);
    const esp_app_desc_t *app = esp_app_get_description();
    char elf_sha[65];
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(app->app_elf_sha256); ++i) {
        elf_sha[2 * i] = hex[app->app_elf_sha256[i] >> 4];
        elf_sha[2 * i + 1] = hex[app->app_elf_sha256[i] & 15];
    }
    elf_sha[64] = '\0';
#define STR(object, key, value) do { if (!cJSON_AddStringToObject(object, key, value)) goto fail; } while (0)
#define NUM(object, key, value) do { if (!cJSON_AddNumberToObject(object, key, value)) goto fail; } while (0)
#define BOOL(object, key, value) do { if (!cJSON_AddBoolToObject(object, key, value)) goto fail; } while (0)
#define OBJ(name) cJSON *name = cJSON_AddObjectToObject(root, #name); if (!name) goto fail
    NUM(root, "schemaVersion", 1);
    STR(root, "deviceId", device_id);
    NUM(root, "uptimeSeconds", esp_timer_get_time() / 1000000);
    NUM(root, "resetReason", esp_reset_reason());
    OBJ(firmware);
    STR(firmware, "project", app->project_name); STR(firmware, "version", app->version);
    STR(firmware, "idfVersion", app->idf_ver); STR(firmware, "elfSha256", elf_sha);
    STR(firmware, "buildDate", app->date); STR(firmware, "buildTime", app->time);
    OBJ(net);
    STR(net, "interface", network.interface_name); STR(net, "hostname", network.hostname);
    STR(net, "mac", network.mac_address); STR(net, "ipv4", network.ipv4_address);
    STR(net, "netmask", network.netmask); STR(net, "gateway", network.gateway);
    STR(net, "dnsMain", network.dns_main); STR(net, "dnsBackup", network.dns_backup);
    STR(net, "dnsFallback", network.dns_fallback);
    BOOL(net, "up", network.up); BOOL(net, "online", network.online); BOOL(net, "dhcp", network.dhcp);
    OBJ(usbState);
    BOOL(usbState, "enabled", usb.driver_enabled); BOOL(usbState, "hidReady", usb.hid_input_ready);
    BOOL(usbState, "transitioning", usb.transitioning || usb.configuration_transitioning);
    NUM(usbState, "lastError", usb.last_error); NUM(usbState, "lastConfigurationError", usb.last_configuration_error);
    NUM(usbState, "transitionFailures", usb.transition_failures);
    NUM(usbState, "configurationFailures", usb.configuration_transaction_failures);
    NUM(usbState, "rollbackFailures", usb.configuration_rollback_failures);
    OBJ(stream);
    BOOL(stream, "ready", video->mode_valid); BOOL(stream, "connected", video->peer_connected);
    NUM(stream, "width", video->width); NUM(stream, "height", video->height); NUM(stream, "fps", video->fps);
    NUM(stream, "refusedWidth", video->refused_width); NUM(stream, "refusedHeight", video->refused_height);
    NUM(stream, "refusedFps", video->refused_fps);
    NUM(stream, "framesSent", video->access_units_sent); NUM(stream, "framesReplaced", video->access_units_replaced);
    NUM(stream, "sendErrors", video->access_units_send_errors);
    NUM(stream, "rtpPackets", video->rtp_packets_sent);
    OBJ(hdmiBridge);
    NUM(hdmiBridge, "setups", receiver.bridge_setups);
    NUM(hdmiBridge, "faultResets", receiver.bridge_fault_resets);
    if (receiver.bridge_fault_seen) {
        cJSON *last_fault = cJSON_AddObjectToObject(hdmiBridge, "lastFault");
        if (!last_fault) goto fail;
        STR(last_fault, "reason", receiver.bridge_fault_reason);
        STR(last_fault, "error", receiver.bridge_fault_error);
        NUM(last_fault, "uptimeSeconds", receiver.bridge_fault_uptime_ms / 1000);
    } else if (!cJSON_AddNullToObject(hdmiBridge, "lastFault")) goto fail;
    if (!webrtc_stats_json_add_hdmi_recovery(hdmiBridge, &receiver)) goto fail;
    OBJ(memory);
    NUM(memory, "internalFree", heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    NUM(memory, "internalMinimum", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    NUM(memory, "psramFree", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    NUM(memory, "psramMinimum", heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    STR(root, "logAvailability", "Serial history and crash dumps are not persisted by this firmware. This bundle contains current state and cumulative error counters.");
    jetkvm_memory_policy_control_free(video);
    return root;
fail:
    jetkvm_memory_policy_control_free(video);
    cJSON_Delete(root);
    return NULL;
#undef STR
#undef NUM
#undef BOOL
#undef OBJ
}

static bool send_chunk(const void *data, size_t size, void *ctx)
{ return httpd_resp_send_chunk(ctx, data, size) == ESP_OK; }

static esp_err_t (*s_hdmi_setup)(void);

void webrtc_transport_set_hdmi_setup_handler(esp_err_t (*request)(void))
{
    s_hdmi_setup = request;
}

static esp_err_t send_text(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t hdmi_handler(httpd_req_t *req)
{
    char query[32] = {0}, action[8] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "action", action, sizeof(action)) != ESP_OK ||
        strcmp(action, "setup") != 0) {
        return send_text(req, "400 Bad Request",
                         "Nothing changed: add ?action=setup to set the HDMI receiver up again.\n");
    }
    const esp_err_t err = s_hdmi_setup ? s_hdmi_setup() : ESP_ERR_NOT_SUPPORTED;
    if (err == ESP_ERR_INVALID_STATE) {
        return send_text(req, "409 Conflict",
                         "Nothing changed: the Mini is installing an update.\n");
    }
    if (err != ESP_OK) {
        return send_text(req, "500 Internal Server Error",
                         "Nothing changed: this firmware cannot set the HDMI receiver up again.\n");
    }
    return send_text(req, "200 OK",
                     "The Mini sets its HDMI receiver up again now, and /webrtc/stats shows the result under hdmiReceiver in a few seconds.\n");
}

static esp_err_t diagnostics_download(httpd_req_t *req)
{
    cJSON *root = collect();
    char *json = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    if (!json) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Diagnostics collection failed");
    static const char readme[] =
        "JetKVM Mini diagnostics\n\n"
        "diagnostics.json contains firmware identity, device ID, network state, USB, video,\n"
        "memory and cumulative error counters. Uptime and reset reason refer to this boot.\n"
        "IP/MAC addresses and the hostname are included for network troubleshooting.\n"
        "Serial history and crash dumps are not persisted and cannot be collected.\n"
        "Passwords, keys, tokens, raw logs and configuration blobs are excluded.\n";
    const diagnostics_zip_entry_t entries[] = {
        {"diagnostics.json", json, strlen(json)},
        {"README.txt", readme, sizeof(readme) - 1},
    };
    httpd_resp_set_type(req, "application/zip");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=jetkvm-mini-diagnostics.zip");
    bool sent = diagnostics_zip_write(entries, sizeof(entries) / sizeof(entries[0]), send_chunk, req);
    cJSON_free(json);
    /* A failed transfer must remain incomplete, never become a valid empty ZIP. */
    return sent ? httpd_resp_send_chunk(req, NULL, 0) : ESP_FAIL;
}

esp_err_t diagnostics_handler(httpd_req_t *req)
{
    const size_t path = strcspn(req->uri, "?");
    if (path == strlen("/diagnostics") && strncmp(req->uri, "/diagnostics", path) == 0) {
        return diagnostics_download(req);
    }
    if (path == strlen("/diagnostics/hdmi") &&
        strncmp(req->uri, "/diagnostics/hdmi", path) == 0) {
        return hdmi_handler(req);
    }
    return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
}
