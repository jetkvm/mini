/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JETKVM_USB_CONFIG_SCHEMA_VERSION 2U
#define JETKVM_USB_CONFIG_RECORD_VERSION 2U
/* Records written before the configuration string. Loading one gives the
 * default configuration string and keeps all other settings. */
#define JETKVM_USB_CONFIG_LEGACY_SCHEMA_VERSION 1U
#define JETKVM_USB_CONFIG_LEGACY_RECORD_VERSION 1U
#define JETKVM_USB_STRING_CAPACITY 32U

/* JetKVM's own USB ID. The IP-KVM OS Services Linux udev rule matches it to
 * grant desktop users access to the device. */
#define JETKVM_USB_DEFAULT_VENDOR_ID 0x399bU
#define JETKVM_USB_DEFAULT_PRODUCT_ID 0x0001U
/* The default before JetKVM had its own ID. Loading a stored record that
 * still carries it with the default strings moves it to the current
 * default; see jetkvm_usb_config_migrate_default_identity. */
#define JETKVM_USB_LEGACY_DEFAULT_VENDOR_ID 0x1d6bU
#define JETKVM_USB_LEGACY_DEFAULT_PRODUCT_ID 0x0104U
#define JETKVM_USB_DEFAULT_SERIAL_NUMBER ""
#define JETKVM_USB_DEFAULT_MANUFACTURER "JetKVM"
#define JETKVM_USB_DEFAULT_PRODUCT "USB Emulation Device"
/* The configuration descriptor string (iConfiguration), as upstream. */
#define JETKVM_USB_DEFAULT_CONFIGURATION "Config 1: HID"

/* The USB controller has IN endpoints 1 to 7 only: TinyUSB gives the
 * ESP32-P4's high-speed controller a transmit FIFO for each of them and no
 * more. */
#define JETKVM_USB_CONFIG_IN_ENDPOINT_LIMIT 7U

/**
 * Complete persistent USB identity and function selection.
 *
 * The P4 firmware implements the three HID functions, mass storage, the USB
 * audio speaker (`audio`), the microphone, and the camera. The first five
 * default to true; the microphone and the camera default to false. The CDC
 * serial console is represented for protocol parity but is not implemented,
 * so it defaults to false and validation rejects attempts to enable it.
 */
typedef struct {
    uint32_t schema_version;
    uint16_t vendor_id;
    uint16_t product_id;
    char serial_number[JETKVM_USB_STRING_CAPACITY];
    char manufacturer[JETKVM_USB_STRING_CAPACITY];
    char product[JETKVM_USB_STRING_CAPACITY];
    char configuration[JETKVM_USB_STRING_CAPACITY];
    bool keyboard;
    bool absolute_mouse;
    bool relative_mouse;
    bool mass_storage;
    bool serial_console;
    bool audio;
    bool microphone;
    bool camera;
} jetkvm_usb_config_t;

/** The USB functions that a caller can name, for example to keep one on. */
typedef enum {
    JETKVM_USB_CONFIG_DEVICE_KEYBOARD = 0,
    JETKVM_USB_CONFIG_DEVICE_ABSOLUTE_MOUSE,
    JETKVM_USB_CONFIG_DEVICE_RELATIVE_MOUSE,
    JETKVM_USB_CONFIG_DEVICE_MASS_STORAGE,
    JETKVM_USB_CONFIG_DEVICE_AUDIO,
    JETKVM_USB_CONFIG_DEVICE_MICROPHONE,
    JETKVM_USB_CONFIG_DEVICE_CAMERA,
} jetkvm_usb_config_device_t;

#define JETKVM_USB_CONFIG_DEVICE_BIT(device) (1U << (unsigned)(device))
/* Mass storage, relative mouse, absolute mouse, microphone and camera. */
#define JETKVM_USB_CONFIG_FIX_CAPACITY 5U

typedef enum {
    JETKVM_USB_CONFIG_SLOT_NONE = 0,
    JETKVM_USB_CONFIG_SLOT_A = 1,
    JETKVM_USB_CONFIG_SLOT_B = 2,
} jetkvm_usb_config_slot_t;

/**
 * Runtime metadata for the A/B record store.
 *
 * A slot error is ESP_OK when that slot contained a valid record and
 * ESP_ERR_NVS_NOT_FOUND when it was empty. Other values retain the reason a
 * slot was rejected. `degraded` is true when at least one non-empty slot was
 * rejected. Corrupt records are recovery information, not a load failure.
 */
typedef struct {
    jetkvm_usb_config_slot_t active_slot;
    uint32_t generation;
    bool defaults_used;
    bool degraded;
    esp_err_t slot_a_error;
    esp_err_t slot_b_error;
} jetkvm_usb_config_store_state_t;

/** Populate upstream-compatible identity and P4-safe function defaults. */
void jetkvm_usb_config_defaults(jetkvm_usb_config_t *config);

/** Validate identity strings, IDs, function flags, the IN endpoint limit,
 *  and the current schema. */
bool jetkvm_usb_config_validate(const jetkvm_usb_config_t *config);

/** Compare two validated or partially constructed configurations by value. */
bool jetkvm_usb_config_equal(const jetkvm_usb_config_t *left,
                             const jetkvm_usb_config_t *right);

/**
 * Atomically replace the USB identity fields.
 *
 * Strings are at most 31 printable ASCII bytes and may be empty, matching the
 * Go JSON/configfs API. IDs must be non-zero.
 */
esp_err_t jetkvm_usb_config_set_identity(
    jetkvm_usb_config_t *config,
    uint16_t vendor_id, uint16_t product_id,
    const char *serial_number, const char *manufacturer,
    const char *product);

/**
 * Replace the configuration descriptor string. The rules are the same as for
 * the identity strings; an empty string gives iConfiguration 0. An invalid
 * string returns ESP_ERR_INVALID_ARG and leaves `config` unchanged.
 */
esp_err_t jetkvm_usb_config_set_configuration_string(
    jetkvm_usb_config_t *config, const char *configuration);

/**
 * Atomically replace the enabled USB functions.
 *
 * Enabling the CDC serial console, or disabling every implemented function,
 * returns ESP_ERR_NOT_SUPPORTED. The all-off combination cannot produce a
 * valid USB descriptor set. A set that needs more IN endpoints than
 * JETKVM_USB_CONFIG_IN_ENDPOINT_LIMIT returns ESP_ERR_INVALID_SIZE. On error
 * `config` is unchanged.
 */
esp_err_t jetkvm_usb_config_set_devices(
    jetkvm_usb_config_t *config,
    bool keyboard, bool absolute_mouse, bool relative_mouse,
    bool mass_storage, bool serial_console, bool audio,
    bool microphone, bool camera);

/**
 * The IN endpoints that the enabled functions of `config` use: one for each
 * HID function, mass storage, the microphone and the camera, and two for the
 * wake HID function and OS Services, which are always present. The speaker
 * uses none. `config` must not be NULL.
 */
unsigned jetkvm_usb_config_in_endpoints(const jetkvm_usb_config_t *config);

/**
 * The fixes for a set of functions that needs more IN endpoints than the
 * controller has. Each fix is one function to turn off that makes the set
 * fit. The candidates, in this order: mass storage, relative mouse, absolute
 * mouse, microphone, camera; only those that are on and whose bit
 * (JETKVM_USB_CONFIG_DEVICE_BIT) is not in `keep`. Never the keyboard.
 * Returns the number of fixes written to `fixes`: 0 when the set fits.
 */
size_t jetkvm_usb_config_fixes(
    const jetkvm_usb_config_t *config, unsigned keep,
    jetkvm_usb_config_device_t fixes[JETKVM_USB_CONFIG_FIX_CAPACITY]);

/**
 * Move the legacy default identity (1d6b:0104 with the default manufacturer
 * and product strings) to the current default ID, keeping the serial number.
 * Any other identity, including a custom one, is left unchanged. Returns
 * true when `config` changed.
 */
bool jetkvm_usb_config_migrate_default_identity(jetkvm_usb_config_t *config);

/** RFC-1982-style uint32 generation ordering used by the A/B store. */
bool jetkvm_usb_config_generation_is_newer(uint32_t candidate,
                                            uint32_t reference);

/** Return the next non-zero serial generation; UINT32_MAX wraps to one. */
uint32_t jetkvm_usb_config_generation_next(uint32_t current);

/**
 * Load the newest valid A/B record from NVS namespace `jkvm_usb`.
 *
 * Outputs are initialized to safe defaults before storage access. Missing,
 * corrupt, unknown-version, or otherwise invalid records are rejected per
 * slot. A valid older slot is used as fallback. If neither slot is valid,
 * safe defaults are returned. A loaded record with the legacy default
 * identity is migrated in memory only; the next save persists it.
 * Record-local recovery returns ESP_OK and is
 * described by `state`; namespace/open failures are returned to the caller
 * while still leaving safe defaults in the outputs.
 */
esp_err_t jetkvm_usb_config_load(
    jetkvm_usb_config_t *config,
    jetkvm_usb_config_store_state_t *state);

/**
 * Persist a validated snapshot to the slot opposite `state->active_slot`.
 *
 * The new record is committed and read back through NVS before `state` is
 * updated. Any write, commit, readback, or verification failure leaves the
 * caller's runtime metadata byte-for-byte unchanged. The owner can therefore
 * load before USB startup, apply a descriptor transaction, call this method,
 * and publish its runtime configuration only after persistence succeeds.
 */
esp_err_t jetkvm_usb_config_save(
    const jetkvm_usb_config_t *config,
    jetkvm_usb_config_store_state_t *state);

#ifdef __cplusplus
}
#endif
