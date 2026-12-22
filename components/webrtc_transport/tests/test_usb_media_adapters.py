#!/usr/bin/env python3
"""Run the setUsbDevices, setUsbDeviceState and getMicrophoneState adapters
against the real USB configuration rules, with stub microphone and USB service
state."""

from pathlib import Path
import subprocess
import tempfile


COMPONENT = Path(__file__).resolve().parents[1]
REPO = COMPONENT.parents[1]
ADAPTERS = (COMPONENT / "webrtc_transport_rpc_adapters.c").read_text()


def function(signature):
    """The definition that starts with signature, to its closing brace."""
    start = ADAPTERS.index(signature)
    pos = ADAPTERS.index("{", start) + 1
    depth = 1
    while depth:
        depth += (ADAPTERS[pos] == "{") - (ADAPTERS[pos] == "}")
        pos += 1
    return ADAPTERS[start:pos]


PREFIX = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "jetkvm_control.h"
#include "jetkvm_microphone.h"
#include "jetkvm_usb_config.h"

static jetkvm_usb_config_t s_configuration;
static esp_err_t s_configuration_error;
static jetkvm_microphone_stats_t s_microphone;

static esp_err_t jetkvm_usb_service_get_configuration(
    jetkvm_usb_config_t *configuration)
{
    *configuration = s_configuration;
    return s_configuration_error;
}

static unsigned s_applied_count;
static jetkvm_usb_config_t s_applied;

static jetkvm_usb_configuration_change_result_t rpc_apply_usb_configuration(
    const jetkvm_usb_config_t *configuration)
{
    s_applied_count++;
    s_applied = *configuration;
    return JETKVM_USB_CONFIGURATION_CHANGE_COMPLETED;
}

void jetkvm_microphone_get_stats(jetkvm_microphone_stats_t *stats)
{
    *stats = s_microphone;
}
"""

MAIN = r"""
static void test_both_mice(void)
{
    jetkvm_usb_config_defaults(&s_configuration);
    s_configuration.relative_mouse = false;
    assert(rpc_set_usb_device_state_adapter(
               JETKVM_USB_DEVICE_RELATIVE_MOUSE, true, NULL) ==
           JETKVM_USB_CONFIGURATION_CHANGE_COMPLETED);
    assert(s_applied_count == 1U);
    assert(s_applied.absolute_mouse && s_applied.relative_mouse);

    jetkvm_usb_devices_t devices = {
        .keyboard = true, .absolute_mouse = true, .relative_mouse = true,
        .mass_storage = true, .audio = true, .microphone = true,
        .camera = true,
    };
    assert(rpc_set_usb_devices_adapter(&devices, NULL) ==
           JETKVM_USB_CONFIGURATION_CHANGE_COMPLETED);
    assert(s_applied_count == 2U);
    assert(s_applied.absolute_mouse && s_applied.relative_mouse);
    assert(s_applied.keyboard && s_applied.mass_storage && s_applied.audio &&
           s_applied.microphone && s_applied.camera);

    devices.serial_console = true;
    assert(rpc_set_usb_devices_adapter(&devices, NULL) ==
           JETKVM_USB_CONFIGURATION_CHANGE_UNSUPPORTED);
    assert(s_applied_count == 2U);
}

static void test_pointer_type(void)
{
    jetkvm_usb_config_defaults(&s_configuration);
    s_configuration.absolute_mouse = false;
    s_applied_count = 0U;
    assert(rpc_set_usb_pointer_type_adapter(JETKVM_USB_POINTER_TOUCH, NULL) ==
           JETKVM_USB_CONFIGURATION_CHANGE_COMPLETED);
    assert(s_applied_count == 1U && s_applied.absolute_mouse);
    assert(s_applied.pointer_type == JETKVM_USB_CONFIG_POINTER_TOUCH);

    s_configuration = s_applied;
    assert(rpc_set_usb_device_state_adapter(
               JETKVM_USB_DEVICE_CAMERA, false, NULL) ==
           JETKVM_USB_CONFIGURATION_CHANGE_COMPLETED);
    assert(s_applied.pointer_type == JETKVM_USB_CONFIG_POINTER_TOUCH);
}

static void test_microphone_state(void)
{
    jetkvm_usb_config_defaults(&s_configuration);
    s_microphone = (jetkvm_microphone_stats_t){ .queued_samples = 1440 };
    jetkvm_microphone_state_t state;
    assert(rpc_get_microphone_state_adapter(&state));
    /* 48 samples are one millisecond at 48 kHz. */
    assert(state.queued_ms == 30);
}

int main(void)
{
    test_both_mice();
    test_pointer_type();
    test_microphone_state();
    puts("USB device and microphone state adapters: PASS");
    return 0;
}
"""

source = PREFIX + "\n".join(
    function(signature)
    for signature in (
        "jetkvm_usb_configuration_change_result_t rpc_set_usb_devices_adapter(",
        "jetkvm_usb_configuration_change_result_t\nrpc_set_usb_device_state_adapter(",
        "jetkvm_usb_configuration_change_result_t\nrpc_set_usb_pointer_type_adapter(",
        "bool rpc_get_microphone_state_adapter(",
    )
) + MAIN

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / "test.c").write_text(source)
    subprocess.run(
        [
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            f"-I{REPO}/components/jetkvm_usb_config/tests/compat",
            f"-I{REPO}/components/jetkvm_usb_config/include",
            f"-I{REPO}/components/control_protocol/include",
            f"-I{REPO}/components/jetkvm_audio/include",
            str(path / "test.c"),
            f"{REPO}/components/jetkvm_usb_config/jetkvm_usb_config_core.c",
            "-o", str(path / "test"),
        ],
        check=True,
    )
    subprocess.run([str(path / "test")], check=True)
