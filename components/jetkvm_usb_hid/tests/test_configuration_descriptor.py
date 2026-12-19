#!/usr/bin/env python3
"""Build the configuration descriptor of every USB device combination with the
production descriptor builder and TinyUSB's macros, then parse it."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
COMPONENT = ROOT / "components/jetkvm_usb_hid"
SOURCE = (COMPONENT / "jetkvm_usb_hid.c").read_text()
TINYUSB = ROOT / "managed_components/espressif__tinyusb/src"
DEVICES = ("keyboard", "absolute_mouse", "relative_mouse", "mass_storage",
           "audio", "microphone", "camera", "os_services")


def between(start, end):
    first = SOURCE.index(start)
    return SOURCE[first:SOURCE.index(end, first) + len(end)] + "\n"


def function(name):
    match = re.search(
        r"^(?:static )?[^\n]+\b" + name + r"\([^;]*?\)\s*\{", SOURCE, re.M
    )
    assert match, name
    end, depth = match.end(), 1
    while depth:
        depth += (SOURCE[end] == "{") - (SOURCE[end] == "}")
        end += 1
    return SOURCE[match.start():end] + "\n"


PREFIX = r"""
#include <stdio.h>
#include <stdlib.h>
#include "tusb_option.h"
#include "common/tusb_common.h"
#include "class/audio/audio.h"
#include "class/hid/hid.h"
#include "class/msc/msc.h"
#include "class/video/video.h"
#include "device/usbd.h"
#include "jetkvm_usb_hid.h"
#include "usb_audio_descriptor.h"
#include "usb_camera_descriptor.h"
#define CONFIG_TINYUSB_DESC_BCD_DEVICE 0x0100
static jetkvm_usb_hid_descriptor_configuration_t
compiled_default_descriptor_configuration(void)
{
    return (jetkvm_usb_hid_descriptor_configuration_t) {0};
}
static const char *default_serial_number(void) { return "SERIAL"; }
"""

MAIN = r"""
static hid_descriptor_bank_t s_bank;

static void print_hex(const uint8_t *bytes, size_t length)
{
    putchar(' ');
    for (size_t i = 0; i < length; ++i) {
        printf("%02x", bytes[i]);
    }
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        const unsigned devices = (unsigned)atoi(argv[i]);
        const jetkvm_usb_hid_descriptor_configuration_t configuration = {
            .vendor_id = 0x1d6b,
            .product_id = 0x0104,
            .serial_number = "",
            .manufacturer = "JetKVM",
            .product = "JetKVM",
            .configuration = "",
            .keyboard = devices & 1U,
            .absolute_mouse = devices & 2U,
            .relative_mouse = devices & 4U,
            .mass_storage = devices & 8U,
            .audio = devices & 16U,
            .microphone = devices & 32U,
            .camera = devices & 64U,
            .os_services = devices & 128U,
        };
        const esp_err_t error = build_descriptor_bank(&s_bank, &configuration);
        printf("%u %d", devices, error);
        if (error == ESP_OK) {
            print_hex(s_bank.interface_by_function, HID_FUNCTION_COUNT);
            print_hex(s_bank.instance_by_function, HID_FUNCTION_COUNT);
            print_hex(s_bank.function_by_instance, HID_INSTANCE_CAPACITY);
            print_hex(s_bank.full_speed_configuration, s_bank.configuration_length);
            print_hex(s_bank.high_speed_configuration, s_bank.configuration_length);
        }
        putchar('\n');
    }
    return 0;
}
"""

COMPAT = {
    "tusb_config.h": "#define CFG_TUSB_MCU OPT_MCU_NONE\n"
                     "#define CFG_TUSB_OS OPT_OS_NONE\n"
                     "#define CFG_TUD_ENABLED 1\n"
                     "#define TUP_DCD_ENDPOINT_MAX 16\n"
                     "#define CFG_TUD_ENDPOINT0_SIZE 64\n",
    "esp_err.h": "#pragma once\n"
                 "typedef int esp_err_t;\n"
                 "#define ESP_OK 0\n"
                 "#define ESP_FAIL -1\n"
                 "#define ESP_ERR_INVALID_ARG 0x102\n"
                 "#define ESP_ERR_INVALID_SIZE 0x104\n"
                 "#define ESP_ERR_NOT_SUPPORTED 0x106\n",
}


def descriptors(data):
    offset = 0
    while offset < len(data):
        length = data[offset]
        assert length >= 2 and offset + length <= len(data), offset
        yield data[offset:offset + length]
        offset += length


def check(name, data, high_speed, devices, interface_by_function,
          instance_by_function, function_by_instance):
    assert data[1] == 2 and data[2] | data[3] << 8 == len(data), name
    interfaces = []
    classes = []
    endpoints = []
    camera_endpoint = None
    camera_input_header = None
    functions = []
    hid_endpoints = []
    current = None
    for descriptor in descriptors(data):
        kind = descriptor[1]
        if kind == 0x0B:
            functions.append((descriptor[2], descriptor[3], descriptor[4], []))
        elif kind == 0x04:
            current = descriptor
            number, alternate, klass = descriptor[2], descriptor[3], descriptor[5]
            if klass == 0x03:
                hid_endpoints.append((number, descriptor[4], []))
            if alternate == 0:
                interfaces.append(number)
                classes.append(klass)
                if functions and klass == functions[-1][2] and \
                        functions[-1][0] <= number:
                    functions[-1][3].append(number)
        elif kind == 0x05:
            address = descriptor[2]
            size = descriptor[4] | descriptor[5] << 8
            assert size <= (1024 if high_speed else 1023), (name, address, size)
            endpoints.append((address, current[5], current[6]))
            if current[5] == 0x03:
                hid_endpoints[-1][2].append(address)
            if current[5] == 0x0E and current[6] == 2:
                camera_endpoint = address
        elif kind == 0x24 and current[5] == 0x0E and current[6] == 2 and \
                descriptor[2] == 0x01:
            camera_input_header = descriptor[6]
    assert interfaces == list(range(data[4])), (name, interfaces, data[4])
    drive = bool(devices & 8)
    enabled = [i for i in range(3) if devices & (1 << i)]
    audio_streams = (devices & 0x30).bit_count()
    expected = [0x08] * drive + [0x03] * len(enabled)
    if audio_streams:
        expected += [0x01] * (audio_streams + 1)
    if devices & 64:
        expected += [0x0e, 0x0e]
    if devices & 128:
        expected.append(0xff)
    assert classes == expected, (name, classes, expected)
    assert len(hid_endpoints) == len(enabled), name
    for instance, function in enumerate(enabled):
        number, _, addresses = hid_endpoints[instance]
        assert addresses[0] == (0x81, 0x82, 0x83)[function], (name, addresses)
        assert number == interface_by_function[function], name
        assert instance_by_function[function] == instance, name
        assert function_by_instance[instance] == function, name
    for function in set(range(3)) - set(enabled):
        assert interface_by_function[function] == instance_by_function[function] == 0xff, name
    for number, count, addresses in hid_endpoints:
        assert len(addresses) == count, (name, number, count, addresses)
        assert addresses[0] & 0x80, (name, number, addresses)
    for first, count, klass, members in functions:
        assert members == list(range(first, first + count)), (name, first, count, members)
    in_class_functions = sum(len(members) for _, _, _, members in functions)
    assert in_class_functions == sum(1 for d in descriptors(data)
                                     if d[1] == 0x04 and d[3] == 0 and d[5] in (0x01, 0x0E)), name
    addresses = [address for address, _, _ in endpoints]
    assert len(addresses) == len(set(addresses)), (name, addresses)
    in_numbers = [address & 0x7F for address, _, _ in endpoints if address & 0x80]
    assert all(1 <= number <= 7 for number in in_numbers), (name, in_numbers)
    if camera_endpoint is not None:
        others = {address & 0x7F for address, klass, _ in endpoints
                  if address & 0x80 and klass != 0x0E}
        assert camera_endpoint == 0x80 | min(set(range(1, 8)) - others), (name, camera_endpoint, others)
        assert camera_input_header == camera_endpoint, name
    return camera_endpoint is not None, set(in_numbers)


with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    for file, text in COMPAT.items():
        (path / file).write_text(text)
    production = (
        between("typedef enum {\n    HID_FUNCTION_KEYBOARD", "#define HID_HS_POLL_INTERVAL 4U")
        + between("static const uint8_t s_keyboard_report_descriptor[]", "} hid_descriptor_bank_t;")
        + "".join(function(name) for name in (
            "copy_usb_string", "descriptor_function_enabled",
            "descriptor_length_for_function", "append_hid_function_descriptor",
            "build_configuration_descriptor", "camera_in_endpoint",
            "layout_functions", "build_descriptor_bank"))
    )
    (path / "test.c").write_text(PREFIX + production + MAIN)
    subprocess.run([
        "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-function", "-Wno-missing-field-initializers",
        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
        "-I" + str(path), "-I" + str(TINYUSB), "-I" + str(COMPONENT),
        "-I" + str(COMPONENT / "include"),
        str(path / "test.c"), "-o", str(path / "test"),
    ], check=True)
    run = subprocess.run([str(path / "test")] + [str(i) for i in range(256)],
                         check=True, capture_output=True, text=True)

built = {}
for line in run.stdout.splitlines():
    fields = line.split()
    devices, error = int(fields[0]), int(fields[1])
    name = "+".join(d for i, d in enumerate(DEVICES) if devices & 1 << i) or "none"
    assert error == 0, (name, error)
    *mapping, full, high = map(bytes.fromhex, fields[2:])
    camera, _ = check(name + " full speed", full, False, devices, *mapping)
    _, in_numbers = check(name + " high speed", high, True, devices, *mapping)
    assert camera == bool(devices & 64), name
    built[devices] = in_numbers

assert sorted(built) == list(range(256))
assert built[255] == set(range(1, 8)), built[255]
print(f"Configuration descriptors: all {len(built)} combinations parse and fit "
      f"IN endpoints 1 to 7: PASS")
