#!/usr/bin/env python3
"""Task stacks that the patches put in PSRAM stay safe there.

A task whose stack is in PSRAM must never run code that turns the flash
cache off (flash or NVS access): its own stack would vanish under it.

- TinyUSB's task runs the firmware's tud_*_cb callbacks. None of them may
  call flash, NVS or OTA functions directly.
- The Ethernet RX task gets a PSRAM stack only when the MAC is not set up
  to work with the cache off, and the firmware never sets that flag.
- A task created with caps must be deleted with vTaskDeleteWithCaps on
  every path, or its PSRAM stack and TCB leak.
"""

from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[2]
CMAKE = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
TINYUSB = ROOT / "patches" / "esp_tinyusb-2.2.1-psram-task-stack.patch"
EMAC = ROOT / "patches" / "esp-idf-6.0.2-emac-rx-task-psram-stack.patch"
FLASH = re.compile(r"\b(nvs_[a-z_]+|esp_partition_(write|erase|read)[a-z_]*|"
                   r"esp_ota_[a-z_]+|esp_flash_[a-z_]+|spi_flash_[a-z_]+)\s*\(")


def added(path):
    return "\n".join(line[1:] for line in path.read_text(encoding="utf-8").splitlines()
                     if line.startswith("+") and not line.startswith("+++"))


def bodies(text):
    """(name, body) of each tud_*_cb function defined in text."""
    for match in re.finditer(r"^[a-z_0-9 ]+?\b(tud_[a-z0-9_]+_cb)\s*\([^;{]*\)\s*\{",
                             text, re.M):
        depth, i = 1, match.end()
        while depth and i < len(text):
            depth += {"{": 1, "}": -1}.get(text[i], 0)
            i += 1
        yield match.group(1), text[match.end():i]


assert ("apply_managed_component_patch("
        "patches/esp_tinyusb-2.2.1-psram-task-stack.patch)") in CMAKE
assert "apply_idf_patch(patches/esp-idf-6.0.2-emac-rx-task-psram-stack.patch)" in CMAKE

tinyusb = added(TINYUSB)
assert "MALLOC_CAP_SPIRAM" in tinyusb and "#if CONFIG_SPIRAM" in tinyusb
# Both the self-delete at the task's end and tinyusb_task_stop().
assert tinyusb.count("vTaskDeleteWithCaps(") == 2, tinyusb

callbacks = 0
for source in list((ROOT / "components").rglob("*.c")) + list((ROOT / "main").rglob("*.c")):
    if "/tests/" in str(source):
        continue
    for name, body in bodies(source.read_text(encoding="utf-8", errors="replace")):
        callbacks += 1
        hit = FLASH.search(body)
        assert not hit, f"{source}:{name} calls {hit.group(1)} on the PSRAM stack"
assert callbacks >= 5, callbacks

emac = added(EMAC)
assert "!(config->flags & ETH_MAC_FLAG_WORK_WITH_CACHE_DISABLE)" in emac
assert "vTaskDeleteWithCaps(emac->rx_task_hdl)" in emac
for source in list((ROOT / "components").rglob("*.c")) + list((ROOT / "main").rglob("*.c")):
    assert "ETH_MAC_FLAG_WORK_WITH_CACHE_DISABLE" not in \
        source.read_text(encoding="utf-8", errors="replace"), source

print("PSRAM task stacks of TinyUSB and the Ethernet RX task: PASS")
