/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_pointer.h"

#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "jetkvm_control.h"
#include "jetkvm_hid_input.h"
#include "jetkvm_usb_hid.h"
#include "jetkvm_usb_service.h"
#include "nvs.h"

#define POINTER_NAMESPACE "jkvm_settings"
#define POINTER_KEY "pointer_type"

static const char *TAG = "jetkvm_pointer";

/* The selected type is not on USB yet: its reconnect failed. A request for it
 * reconnects again instead of reporting success. Only the RPC worker sets the
 * type, one request at a time. */
static bool s_pending;

/* The RPC names, by jetkvm_usb_hid_pointer_type_t, which is the stored value. */
static const char *const s_names[] = {"mouse", "pen", "hybrid"};
#define POINTER_TYPES (sizeof(s_names) / sizeof(s_names[0]))

static esp_err_t load(uint8_t *type)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open(POINTER_NAMESPACE, NVS_READONLY, &handle);
    if (error != ESP_OK) {
        return error;
    }
    error = nvs_get_u8(handle, POINTER_KEY, type);
    nvs_close(handle);
    return error == ESP_OK && *type >= POINTER_TYPES ? ESP_ERR_INVALID_STATE : error;
}

static esp_err_t save(uint8_t type)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open(POINTER_NAMESPACE, NVS_READWRITE, &handle);
    if (error != ESP_OK) {
        return error;
    }
    error = nvs_set_u8(handle, POINTER_KEY, type);
    if (error == ESP_OK) {
        error = nvs_commit(handle);
    }
    nvs_close(handle);
    return error;
}

static const char *rpc_get(void *ctx)
{
    (void)ctx;
    return s_names[jetkvm_usb_hid_get_pointer_type()];
}

static const char *rpc_set(const char *name, void *ctx)
{
    (void)ctx;
    uint8_t type = 0U;
    while (type < POINTER_TYPES && strcmp(name, s_names[type]) != 0) {
        type++;
    }
    if (type == POINTER_TYPES) {
        return "type must be mouse, pen or hybrid";
    }
    const jetkvm_usb_hid_pointer_type_t previous = jetkvm_usb_hid_get_pointer_type();
    if (type == (uint8_t)previous && !s_pending) {
        return NULL;
    }
    if (type != (uint8_t)previous) {
        esp_err_t error = save(type);
        if (error != ESP_OK) {
            ESP_LOGW(TAG, "pointer type not saved: %s", esp_err_to_name(error));
            return "Pointer type not saved";
        }
        jetkvm_usb_hid_set_pointer_type((jetkvm_usb_hid_pointer_type_t)type);
    }
    /* Only the pen has another descriptor: a change to or from it reconnects
     * USB. The others take effect at once. */
    s_pending = s_pending || (previous == JETKVM_USB_HID_POINTER_PEN) !=
                                 (type == JETKVM_USB_HID_POINTER_PEN);
    /* After the switch: a button pressed before it is released, and a report
     * after it has the new type. The old descriptor stays until the
     * reconnect, so the release reaches the interface that pressed. */
    const esp_err_t release = jetkvm_hid_input_release_all();
    if (release != ESP_OK) {
        ESP_LOGW(TAG, "input not released: %s", esp_err_to_name(release));
    }
    if (s_pending && jetkvm_usb_service_reenumerate() !=
                         JETKVM_USB_SERVICE_CONFIGURATION_COMPLETED) {
        return "Pointer type saved; USB could not reconnect";
    }
    s_pending = false;
    ESP_LOGI(TAG, "pointer type %s", s_names[type]);
    return NULL;
}

void jetkvm_pointer_start(void)
{
    uint8_t type = JETKVM_USB_HID_POINTER_MOUSE;
    esp_err_t error = load(&type);
    if (error == ESP_OK) {
        jetkvm_usb_hid_set_pointer_type((jetkvm_usb_hid_pointer_type_t)type);
    } else if (error != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "pointer type unreadable, using the mouse: %s",
                 esp_err_to_name(error));
    }
    jetkvm_control_set_default_pointer_context(&(jetkvm_pointer_context_t){
        .get = rpc_get,
        .set = rpc_set,
    });
}
