#!/usr/bin/env python3
"""The EMAC patches applied in CMake order, then checked as apply_idf_patch does on a second configure."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
cmake = (root / "CMakeLists.txt").read_text()
names = re.findall(r"apply_idf_patch\(patches/(esp-idf-6\.0\.2-emac-[^)]+\.patch)\)", cmake)
assert names == [
    "esp-idf-6.0.2-emac-dma-status.patch",
    "esp-idf-6.0.2-emac-rx-task-psram-stack.patch",
    "esp-idf-6.0.2-emac-rx-counters.patch",
    "esp-idf-6.0.2-emac-forward-error-frames.patch",
    "esp-idf-6.0.2-emac-tx-status.patch",
    "esp-idf-6.0.2-emac-rx-error-hook.patch",
], names
idf = Path(os.environ.get("IDF_PATH", "/nonexistent"))
if not (idf / "components/esp_eth").is_dir():
    print("SKIP EMAC patch reapply: needs IDF_PATH")
    raise SystemExit(0)

flags = ["--whitespace=nowarn", "--ignore-space-change", "--ignore-whitespace"]


def git_apply(cwd, *extra):
    return subprocess.run(["git", "apply", *flags, *extra], cwd=cwd, capture_output=True).returncode == 0


with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    for name in ("components/esp_eth", "components/hal/emac_hal.c",
                 "components/hal/esp32/include/hal/emac_ll.h",
                 "components/hal/esp32p4/include/hal/emac_ll.h"):
        target = tmp / name
        target.parent.mkdir(parents=True, exist_ok=True)
        (shutil.copytree if (idf / name).is_dir() else shutil.copyfile)(idf / name, target)
    patches = [root / "patches" / name for name in names]
    # The image's tree may already carry the patches from idf.py reconfigure.
    for patch in reversed(patches):
        if git_apply(tmp, "--reverse", "--check", str(patch)):
            assert git_apply(tmp, "--reverse", str(patch)), patch.name
    for patch in patches:
        assert git_apply(tmp, str(patch)), f"{patch.name} does not apply after the patches before it"
    for patch in patches:
        assert not git_apply(tmp, "--check", str(patch)), patch.name
        assert git_apply(tmp, "--reverse", "--check", str(patch)), \
            f"{patch.name} no longer reverses once all EMAC patches are applied"
print("ESP-IDF EMAC patches: apply in order and each reads as applied afterwards: PASS")
