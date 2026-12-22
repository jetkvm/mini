#!/usr/bin/env python3
"""Static contract for idempotent all-up HID release."""

from pathlib import Path
import re


SOURCE = (
    Path(__file__).resolve().parents[1] / "jetkvm_usb_hid.c"
).read_text(encoding="utf-8")


def function(name):
    match = re.search(
        r"^(?:static )?esp_err_t " + name + r"\(void\)\n\{(.*?)\n\}",
        SOURCE, re.DOTALL | re.MULTILINE)
    assert match is not None, f"{name} implementation is missing"
    return match.group(1)


body = function("jetkvm_usb_hid_release_all")

# The keyboard decision is based on state committed only after TinyUSB
# accepted a report. A detach/reset callback also clears these shadows.
for shadow in ("s_ctx.keyboard_modifier", "s_ctx.keyboard_keys"):
    assert shadow in body, f"release_all does not snapshot {shadow}"

assert re.search(
    r"if \(!keyboard_released &&\s*"
    r"active_function_enabled\(HID_FUNCTION_KEYBOARD\)\)",
    body,
)

# A true down state retains the original fail-closed transmit paths.
for call in (
    "jetkvm_usb_hid_keyboard_report(0, NULL)",
    "release_absolute_buttons()",
    "release_relative_buttons()",
):
    assert call in body, f"release path disappeared: {call}"

# Each mouse sends a release only when TinyUSB took a press from it.
for name, pressed in (
    ("release_absolute_buttons", "s_ctx.absolute_pressed"),
    ("release_relative_buttons", "s_ctx.relative_pressed"),
):
    release = function(name)
    assert pressed in release, f"{name} does not check {pressed}"
    assert re.search(r"return pressed \? send_\w+\(&released(?:, false)?\) : ESP_OK;",
                     release), name

print("idempotent release-all static contract: OK")
