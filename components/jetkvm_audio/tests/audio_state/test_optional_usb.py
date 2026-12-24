#!/usr/bin/env python3
"""Exercise the actual optional-function descriptor fallback before USB install."""
from pathlib import Path
import re
import subprocess
import tempfile
root = Path(__file__).resolve().parents[4]
source = (root / "components/jetkvm_usb_hid/jetkvm_usb_hid.c").read_text()
start = source.index("    esp_err_t optional_error = ESP_OK;", source.index("esp_err_t jetkvm_usb_hid_init(void)"))
block = source[start:source.index("    error = msc_reader_install(&config);", start)]
layout = re.search(r"static void layout_functions\(hid_descriptor_bank_t \*bank\)\n\{\n.*?\n\}\n", source, re.S)
assert layout, "missing layout_functions"
prefix = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int esp_err_t;
#define ESP_OK 0
#define HID_FS_POLL_INTERVAL 1
#define HID_HS_POLL_INTERVAL 4
#define JETKVM_USB_HID_INTERFACE_DISABLED UINT8_MAX
#define JETKVM_USB_AUDIO_DESC_LEN(streams) (30U + (streams) * 100U)
#define JETKVM_USB_CAMERA_DESC_LEN 400U
#define OS_SERVICES_DESC_LEN 23U
#define TUD_MSC_DESC_LEN 23U
#define portENTER_CRITICAL(p) (++s_lock_depth)
#define portEXIT_CRITICAL(p) (assert(s_lock_depth > 0), --s_lock_depth)
#define ESP_LOGW(...) ((void)0)
static int s_lock_depth;
static struct { bool initializing; struct { int last_error; } state; } s_ctx;
typedef struct {
    bool audio, microphone, camera, os_services, mass_storage;
    uint8_t hid_interface_count;
    uint16_t hid_configuration_length;
    uint8_t interface_count;
    uint16_t configuration_length;
    uint8_t audio_interface, camera_interface, mass_storage_interface,
        os_services_interface;
    uint8_t full_speed_configuration[16], high_speed_configuration[16];
} hid_descriptor_bank_t;
enum { AUDIO, MICROPHONE, CAMERA };
static unsigned prepares[3], builds;
static int prepare_errors[3], build_error;
static hid_descriptor_bank_t built;
static int jetkvm_audio_prepare_usb(void) { ++prepares[AUDIO]; return prepare_errors[AUDIO]; }
static int jetkvm_microphone_prepare_usb(void) { ++prepares[MICROPHONE]; return prepare_errors[MICROPHONE]; }
static int jetkvm_camera_prepare_usb(void) { ++prepares[CAMERA]; return prepare_errors[CAMERA]; }
static int build_configuration_descriptor(const hid_descriptor_bank_t *bank, unsigned interval, uint8_t *destination) {
    assert(s_lock_depth == 1);
    assert(interval == HID_FS_POLL_INTERVAL || interval == HID_HS_POLL_INTERVAL);
    built = *bank;
    destination[0] = bank->interface_count;
    ++builds;
    return build_error;
}
"""
middle = r"""
static int last_optional_error;
static int prepare(hid_descriptor_bank_t *descriptor_bank) {
    int error = 0;
"""
suffix = r"""
    last_optional_error = optional_error;
    return error;
}
/* Three HID interfaces (keyboard, two mice) and their descriptors. */
static hid_descriptor_bank_t full_bank(void) {
    hid_descriptor_bank_t bank = {
        .audio = true, .microphone = true, .camera = true,
        .os_services = true, .mass_storage = true,
        .hid_interface_count = 3, .hid_configuration_length = 100,
    };
    layout_functions(&bank);
    return bank;
}
static void reset(void) {
    memset(prepares, 0, sizeof(prepares));
    memset(prepare_errors, 0, sizeof(prepare_errors));
    builds = 0; build_error = 0; last_optional_error = 0;
    memset(&built, 0, sizeof(built));
    s_ctx.initializing = true; s_ctx.state.last_error = 0;
}
int main(void) {
    hid_descriptor_bank_t bank = full_bank();
    /* Audio control 3, speaker 4, microphone 5, camera 6-7, mass storage 8,
     * OS Services 9. */
    assert(bank.audio_interface == 3 && bank.camera_interface == 6 &&
           bank.mass_storage_interface == 8 &&
           bank.os_services_interface == 9 && bank.interface_count == 10);
    assert(bank.configuration_length == 100 + 230 + 400 + 23 + 23);

    reset();
    assert(!prepare(&bank) && !builds && !last_optional_error);
    assert(prepares[AUDIO] == 1 && prepares[MICROPHONE] == 1 && prepares[CAMERA] == 1);
    assert(bank.audio && bank.microphone && bank.camera);

    /* The speaker fails: the audio function keeps the microphone stream. */
    reset(); bank = full_bank(); prepare_errors[AUDIO] = 12;
    assert(!prepare(&bank) && last_optional_error == 12 && builds == 2);
    assert(!bank.audio && bank.microphone && bank.camera);
    assert(prepares[MICROPHONE] == 1 && prepares[CAMERA] == 1);
    assert(bank.audio_interface == 3 && bank.camera_interface == 5 &&
           bank.mass_storage_interface == 7 &&
           bank.os_services_interface == 8 && bank.interface_count == 9);
    assert(bank.configuration_length == 100 + 130 + 400 + 23 + 23);
    assert(built.interface_count == 9 && !built.audio && built.microphone);
    assert(bank.full_speed_configuration[0] == 9 && bank.high_speed_configuration[0] == 9);
    assert(s_ctx.initializing && s_lock_depth == 0);

    /* The camera fails: mass storage and OS Services move into the camera's
     * two numbers. */
    reset(); bank = full_bank(); prepare_errors[CAMERA] = 7;
    assert(!prepare(&bank) && last_optional_error == 7 && builds == 2);
    assert(bank.audio && bank.microphone && !bank.camera);
    assert(bank.mass_storage_interface == 6 &&
           bank.os_services_interface == 7 && bank.interface_count == 8);
    assert(bank.configuration_length == 100 + 230 + 23 + 23);

    /* Every optional function fails: the first error is kept, and the HID,
     * OS Services and mass storage interfaces stay. */
    reset(); bank = full_bank();
    prepare_errors[AUDIO] = 3; prepare_errors[MICROPHONE] = 4; prepare_errors[CAMERA] = 5;
    assert(!prepare(&bank) && last_optional_error == 3 && builds == 2);
    assert(!bank.audio && !bank.microphone && !bank.camera);
    assert(bank.mass_storage_interface == 3 &&
           bank.os_services_interface == 4 && bank.interface_count == 5);
    assert(bank.configuration_length == 100 + 23 + 23);

    /* An absent function is not prepared, and nothing is rebuilt. */
    reset(); bank = full_bank(); bank.audio = false; bank.camera = false;
    layout_functions(&bank);
    prepare_errors[AUDIO] = 9; prepare_errors[CAMERA] = 9;
    assert(!prepare(&bank) && !builds && !last_optional_error);
    assert(!prepares[AUDIO] && prepares[MICROPHONE] == 1 && !prepares[CAMERA]);

    /* Without OS Services the interface stays disabled. */
    reset(); bank = full_bank(); bank.os_services = false; layout_functions(&bank);
    prepare_errors[MICROPHONE] = 6;
    assert(!prepare(&bank) && builds == 2 && bank.audio && !bank.microphone);
    assert(bank.os_services_interface == JETKVM_USB_HID_INTERFACE_DISABLED);
    assert(bank.camera_interface == 5 && bank.mass_storage_interface == 7 &&
           bank.interface_count == 8);

    /* A failed rebuild ends initialization with its error. */
    reset(); bank = full_bank(); prepare_errors[AUDIO] = 12; build_error = 1;
    assert(prepare(&bank) == 1 && builds == 1);
    assert(!s_ctx.initializing && s_ctx.state.last_error == 1 && s_lock_depth == 0);
    puts("Optional audio/microphone/camera allocation failure preserves HID/MSC/OS Services descriptors: PASS");
}
"""
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / 'test.c').write_text(prefix + layout.group(0) + middle + block + suffix)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
