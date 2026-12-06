#!/usr/bin/env python3
"""Run the checkUsbDevices and getMicrophoneState adapters against the real
USB configuration rules, with stub microphone and USB service state."""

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

void jetkvm_microphone_get_stats(jetkvm_microphone_stats_t *stats)
{
    *stats = s_microphone;
}
"""

MAIN = r"""
static void test_check(void)
{
    jetkvm_usb_devices_t devices = {
        .keyboard = true, .absolute_mouse = true, .relative_mouse = true,
        .mass_storage = true, .audio = true, .microphone = true,
    };
    jetkvm_usb_devices_t keep = { 0 };
    jetkvm_usb_devices_check_t check;
    memset(&check, 0xa5, sizeof(check));
    assert(rpc_check_usb_devices_adapter(&devices, &keep, &check));
    assert(check.fits && check.fix_count == 0U);

    devices.camera = true;
    assert(rpc_check_usb_devices_adapter(&devices, &keep, &check));
    assert(!check.fits && check.fix_count == 5U);
    assert(check.fixes[0] == JETKVM_USB_DEVICE_MASS_STORAGE);
    assert(check.fixes[1] == JETKVM_USB_DEVICE_RELATIVE_MOUSE);
    assert(check.fixes[2] == JETKVM_USB_DEVICE_ABSOLUTE_MOUSE);
    assert(check.fixes[3] == JETKVM_USB_DEVICE_MICROPHONE);
    assert(check.fixes[4] == JETKVM_USB_DEVICE_CAMERA);

    keep.camera = true;
    keep.relative_mouse = true;
    keep.keyboard = true;
    assert(rpc_check_usb_devices_adapter(&devices, &keep, &check));
    assert(!check.fits && check.fix_count == 3U);
    assert(check.fixes[0] == JETKVM_USB_DEVICE_MASS_STORAGE);
    assert(check.fixes[1] == JETKVM_USB_DEVICE_ABSOLUTE_MOUSE);
    assert(check.fixes[2] == JETKVM_USB_DEVICE_MICROPHONE);

    keep = (jetkvm_usb_devices_t){ .mass_storage = true,
        .absolute_mouse = true, .relative_mouse = true,
        .microphone = true, .camera = true };
    assert(rpc_check_usb_devices_adapter(&devices, &keep, &check));
    assert(!check.fits && check.fix_count == 0U);

    /* The speaker uses no IN endpoint. */
    devices.mass_storage = false;
    assert(rpc_check_usb_devices_adapter(&devices, &keep, &check));
    assert(check.fits && check.fix_count == 0U);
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
    test_check();
    test_microphone_state();
    puts("USB device check and microphone state adapters: PASS");
    return 0;
}
"""

source = PREFIX + "\n".join(
    function(signature)
    for signature in (
        "bool rpc_check_usb_devices_adapter(",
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
