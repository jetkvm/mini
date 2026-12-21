#!/usr/bin/env python3
"""The color-label patch applies after the other esp_h264 patches, and a second
configure finds every esp_h264 patch applied.

With the label on, the SPS describes limited-range BT.601 with the primaries
and transfer function of sRGB. With it off, the SPS is byte for byte the one
the component wrote before. The video code turns it on for the TC358743 only.
"""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
COMPONENT = Path("managed_components/espressif__esp_h264")
PATCH = "patches/esp_h264-1.4.1-color-label.patch"
SETTER = "void esp_h264_enc_hw_set_color_bt601(bool enable);"
MODES = [(1920, 1080, 30), (1680, 1050, 30), (1440, 900, 30), (1280, 1024, 30), (1280, 800, 60), (1280, 720, 60),
         (1280, 720, 30), (1152, 864, 60), (1024, 768, 60), (800, 600, 60), (720, 480, 60), (640, 480, 60)]

HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include "h264_nal.h"
#ifdef LABEL
void esp_h264_enc_hw_set_color_bt601(bool enable);
#endif
int main(int argc, char **argv) {
    static uint8_t buffer[SPS_PPS_BUF_SIZE];
    (void)argc;
#ifdef LABEL
    esp_h264_enc_hw_set_color_bt601(atoi(argv[4]));
#endif
    uint32_t sps = esp_h264_enc_set_sps(buffer, sizeof(buffer), atoi(argv[2]), atoi(argv[1]), atoi(argv[3]));
    uint32_t pps = esp_h264_enc_set_pps(buffer + (sps >> 3), sizeof(buffer) - (sps >> 3), 20, true);
    if (sps % 8 || pps % 8 || (sps + pps) / 8 > sizeof(buffer)) return 1;
    for (uint32_t i = 0; i < sps / 8; i++) printf("%02x", buffer[i]);
    return 0;
}
'''


class Bits:
    def __init__(self, nal):
        self.bits = "".join(f"{byte:08b}" for byte in nal.replace(b"\0\0\3", b"\0\0"))

    def u(self, count):
        value, self.bits = int(self.bits[:count], 2), self.bits[count:]
        return value

    def ue(self):
        zeros = self.bits.index("1")
        return self.u(2 * zeros + 1) - 1


def parse(nal):
    assert nal[:5] == bytes((0, 0, 0, 1, 0x67)), nal.hex()
    bits, sps = Bits(nal[5:]), {}
    for name in ("profile", "constraints", "level"):
        sps[name] = bits.u(8)
    for name in ("id", "frame_num_bits", "order_type", "references"):
        sps[name] = bits.ue()
    sps["gaps"] = bits.u(1)
    sps["size"] = bits.ue(), bits.ue(), bits.u(1), bits.u(1)
    sps["crop"] = [bits.ue() for _ in range(4)] if bits.u(1) else None
    assert bits.u(1) == 1, "no VUI"
    sps["aspect_overscan"] = bits.u(2)
    label = None
    if bits.u(1):
        label = {"format": bits.u(3), "full_range": bits.u(1)}
        if bits.u(1):
            label.update(primaries=bits.u(8), transfer=bits.u(8), matrix=bits.u(8))
    sps["chroma_location"] = bits.u(1)
    sps["timing"] = (bits.u(32), bits.u(32), bits.u(1)) if bits.u(1) else None
    sps["rest"] = bits.u(4)
    assert re.fullmatch("10{0,7}", bits.bits), bits.bits
    return sps, label


cmake = (ROOT / "CMakeLists.txt").read_text()
call = f"apply_managed_component_patch({PATCH})\n"
region = cmake[cmake.index("apply_managed_component_patch(patches/esp_h264-"):cmake.index(call)] + call
assert "apply_managed_component_patch(patches/esp_h264-1.4.1-frame-qp.patch)" in region

video = (ROOT / "components/jetkvm_video/jetkvm_video.c").read_text()
create = video.index("esp_h264_enc_hw_new(&hw_cfg, &hw_enc)")
assert "esp_h264_enc_hw_set_color_bt601(!tc_bridge_is_lt7911exs());" in video[:create]
assert video.count("esp_h264_enc_hw_set_color_bt601(") == 1

with tempfile.TemporaryDirectory(prefix="h264-color-label-") as directory:
    work = Path(directory)
    subprocess.run(["git", "init", "-q", str(work)], check=True)
    shutil.copytree(ROOT / COMPONENT, work / COMPONENT)
    shutil.copytree(ROOT / "patches", work / "patches")
    script = work / "configure.cmake"
    script.write_text(f'set(CMAKE_SOURCE_DIR "{work}")\n'
                      f'include("{ROOT}/cmake/apply_managed_component_patch.cmake")\n' + region)
    for _ in range(2):
        result = subprocess.run(["cmake", "-P", str(script)], cwd=work, capture_output=True, text=True)
        output = result.stdout + result.stderr
        assert result.returncode == 0, output
    for patch in sorted(set(re.findall(r"^apply_managed_component_patch\((.*)\)$", region, re.M))):
        assert f"Managed-component patch already applied: {patch}" in output, (patch, output)
    assert SETTER in (work / COMPONENT / "hw/include/esp_h264_enc_single_hw.h").read_text()

    source = work / COMPONENT / "hw/src"
    size = re.search(r"#define SPS_PPS_BUF_SIZE\s+\((\d+)\)", (source / "esp_h264_enc_hw_param.c").read_text())
    stubs = work / "stubs"
    (stubs / "soc").mkdir(parents=True)
    (stubs / "soc/soc_caps.h").touch()
    (stubs / "esp_h264_efuse.h").touch()
    (work / "main.c").write_text(HARNESS)

    def headers(*arguments, define=()):
        subprocess.run(["cc", "-std=gnu11", "-w", f"-DSPS_PPS_BUF_SIZE={size[1]}", *define, "-I", str(stubs),
                        "-I", str(source), str(work / "main.c"), str(source / "h264_nal.c"), "-o", str(work / "sps")],
                       check=True)
        return [bytes.fromhex(subprocess.run([str(work / "sps"), *map(str, mode), *arguments], check=True,
                                             capture_output=True, text=True).stdout) for mode in MODES]

    labelled = headers("1", define=("-DLABEL",))
    unlabelled = headers("0", define=("-DLABEL",))
    subprocess.run(["git", "apply", "--reverse", PATCH], cwd=work, check=True)
    before = headers()

assert unlabelled == before, "the SPS changed with the label off"
for mode, with_label, without in zip(MODES, labelled, before):
    sps, label = parse(with_label)
    assert label == {"format": 5, "full_range": 0, "primaries": 1, "transfer": 13, "matrix": 6}, (mode, label)
    assert (sps, None) == parse(without), (mode, sps)
    assert sps["timing"] == (1, 2 * mode[2], 1), (mode, sps)
print("H264 color label patch: BT.601 limited range with sRGB primaries and transfer when on, "
      "the former SPS when off: PASS")
