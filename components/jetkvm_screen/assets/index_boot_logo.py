import re
import sys
from pathlib import Path


def index_logo(source):
    start, body = source.split("img_boot_logo_2_map[] = {")
    data, descriptor = body.split("};", 1)
    raw = bytes(int(value, 16) for value in data.strip().rstrip(",").split(","))
    width = int(re.search(r"\.header\.w = (\d+)", descriptor)[1])
    height = int(re.search(r"\.header\.h = (\d+)", descriptor)[1])
    stride = f".header.stride = {width * 4},"
    if ("LV_COLOR_FORMAT_ARGB8888" not in descriptor or stride not in descriptor
            or len(raw) != width * height * 4):
        raise ValueError("Expected a packed ARGB8888 boot logo")

    palette = {}
    indices = bytearray()
    for pos in range(0, len(raw), 4):
        pixel = raw[pos:pos + 4]
        index = palette.setdefault(pixel, len(palette))
        if index >= 256:
            raise ValueError("Boot logo has more than 256 colors")
        indices.append(index)

    # LVGL reads all 256 BGRA entries before the first row of indices.
    packed = b"".join(palette).ljust(256 * 4, b"\0") + indices
    rows = [", ".join(f"0x{v:02x}" for v in packed[i:i + 16]) for i in range(0, len(packed), 16)]
    descriptor = descriptor.replace("LV_COLOR_FORMAT_ARGB8888", "LV_COLOR_FORMAT_I8")
    descriptor = descriptor.replace(stride, f".header.stride = {width},")
    return start + "img_boot_logo_2_map[] = {\n    " + ",\n    ".join(rows) + "\n};" + descriptor


if __name__ == "__main__":
    Path(sys.argv[2]).write_text(index_logo(Path(sys.argv[1]).read_text()))
