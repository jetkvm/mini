#!/usr/bin/env python3
"""The frame-QP patch applies after the other esp_h264 patches, and a second
configure finds every esp_h264 patch applied.

git apply reverse-checks each patch on the patched component, so a later
patch must leave the context lines of the earlier ones as they are.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
COMPONENT = Path("managed_components/espressif__esp_h264")
PATCH = "patches/esp_h264-1.4.1-frame-qp.patch"

cmake = (ROOT / "CMakeLists.txt").read_text()
start = cmake.index("apply_managed_component_patch(patches/esp_h264-")
end = cmake.index(f"apply_managed_component_patch({PATCH})")
region = cmake[start:end] + f"apply_managed_component_patch({PATCH})\n"
assert "apply_managed_component_patch(patches/esp_h264-1.4.1-overflow-qp.patch)" in region
patches = sorted({line.split("(")[1].rstrip(")") for line in region.splitlines()
                  if line.startswith("apply_managed_component_patch(")})

with tempfile.TemporaryDirectory(prefix="h264-frame-qp-") as directory:
    work = Path(directory)
    subprocess.run(["git", "init", "-q", str(work)], check=True)
    shutil.copytree(ROOT / COMPONENT, work / COMPONENT)
    shutil.copytree(ROOT / "patches", work / "patches")
    script = work / "configure.cmake"
    script.write_text(
        f'set(CMAKE_SOURCE_DIR "{work}")\n'
        f'include("{ROOT}/cmake/apply_managed_component_patch.cmake")\n' + region
    )
    for attempt in range(2):
        result = subprocess.run(["cmake", "-P", str(script)], cwd=work,
                                capture_output=True, text=True)
        output = result.stdout + result.stderr
        assert result.returncode == 0, output
    for patch in patches:
        assert f"Managed-component patch already applied: {patch}" in output, (patch, output)

    header = (work / COMPONENT / "hw/include/esp_h264_enc_single_hw.h").read_text()
    for declaration in (
        "esp_h264_err_t esp_h264_enc_hw_get_frame_qp_x100(esp_h264_enc_handle_t enc, uint32_t *out_qp_x100);",
        "esp_h264_err_t esp_h264_enc_hw_set_qp_range(esp_h264_enc_handle_t enc, uint8_t qp_min, uint8_t qp_max);",
    ):
        assert declaration in header, declaration
print("H264 frame QP patch: applies after the other esp_h264 patches, and a second configure: PASS")
