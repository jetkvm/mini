#include "jetkvm_vnc.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "jetkvm_control.h"
#include "nvs.h"
#include "rfb_auth.h"
#include "vnc_server.h"

#define NVS_NAMESPACE "jk_vnc"
#define NVS_KEY "settings"

static const char *TAG = "vnc";
static const char s_storage_error[] = "failed to save the VNC settings";

/* One NVS entry, so that a failed save leaves the old settings whole. */
typedef struct {
    uint8_t enabled;
    char password[RFB_PASSWORD_MAX + 1U];
} settings_t;

static StaticSemaphore_t s_lock_memory;
static SemaphoreHandle_t s_lock;
static settings_t s_settings;

static void load(settings_t *settings)
{
    nvs_handle_t handle;
    *settings = (settings_t) {0};
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    size_t size = sizeof(*settings);
    if (nvs_get_blob(handle, NVS_KEY, settings, &size) != ESP_OK ||
        size != sizeof(*settings) ||
        settings->password[RFB_PASSWORD_MAX] != '\0' ||
        !rfb_password_valid(settings->password)) {
        *settings = (settings_t) {0};
    }
    nvs_close(handle);
}

static esp_err_t store(const settings_t *settings)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (error != ESP_OK) {
        return error;
    }
    error = nvs_set_blob(handle, NVS_KEY, settings, sizeof(*settings));
    if (error == ESP_ERR_NVS_REMOVE_FAILED) {
        /* The new value is written, and NVS removes the old one at its next
         * start. */
        error = ESP_OK;
    }
    if (error == ESP_OK) {
        error = nvs_commit(handle);
    }
    nvs_close(handle);
    return error;
}

static const char *apply_locked(const settings_t *settings)
{
    const esp_err_t error = store(settings);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "settings not saved: %s", esp_err_to_name(error));
        return s_storage_error;
    }
    s_settings = *settings;
    vnc_server_configure(s_settings.enabled, s_settings.password);
    return NULL;
}

static void get_state(jetkvm_vnc_state_t *state, void *ctx)
{
    (void)ctx;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *state = (jetkvm_vnc_state_t) {
        .enabled = s_settings.enabled,
        .password_set = s_settings.password[0] != '\0',
        .port = VNC_PORT,
        .error = s_settings.enabled ? vnc_server_error() : NULL,
    };
    xSemaphoreGive(s_lock);
}

static const char *set_enabled(bool enabled, void *ctx)
{
    (void)ctx;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const char *error = NULL;
    if (enabled && s_settings.password[0] == '\0') {
        error = "set a VNC password first";
    } else if (enabled != s_settings.enabled) {
        settings_t next = s_settings;
        next.enabled = enabled;
        error = apply_locked(&next);
    }
    xSemaphoreGive(s_lock);
    return error;
}

static const char *set_password(const char *password, void *ctx)
{
    (void)ctx;
    if (password[0] != '\0' && !rfb_password_valid(password)) {
        return "the VNC password must have 1 to 8 printable ASCII characters";
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    settings_t next = {.enabled = s_settings.enabled && password[0] != '\0'};
    memcpy(next.password, password, strlen(password));
    const char *error = apply_locked(&next);
    xSemaphoreGive(s_lock);
    return error;
}

esp_err_t jetkvm_vnc_start(const char *name)
{
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_memory);
    load(&s_settings);
    const esp_err_t error = vnc_server_start(name);
    vnc_server_configure(s_settings.enabled, s_settings.password);
    jetkvm_control_set_default_vnc_context(&(jetkvm_vnc_context_t) {
        .get_state = get_state,
        .set_enabled = set_enabled,
        .set_password = set_password,
    });
    return error;
}
