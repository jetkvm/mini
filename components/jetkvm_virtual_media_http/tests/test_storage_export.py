"""Run the HTTP, FatFs reader and OTA admission code against fake I/O."""
from pathlib import Path
import re
import subprocess
import tempfile


http = Path(__file__).resolve().parents[1]
vm = http.parent / "jetkvm_virtual_media"
media = (vm / "jetkvm_virtual_media.c").read_text()
ota = (http.parent / "jetkvm_ota/jetkvm_ota.c").read_text()
handler = (http / "storage_export.c").read_text()


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


production = "\n".join([
    *re.findall(r"^#define TF_UPLOAD_.*SUFFIX .*$", media, re.M),
    section(media, "static bool valid_filename(", "static esp_err_t trim_url("),
    section(media, "static bool filename_has_suffix_ascii_case_insensitive(",
            "static bool image_fits_lun("),
    section(media, "static bool upload_has_writer_locked(",
            "static jetkvm_virtual_media_format_result_t format_exfat_locked("),
    section(media, "esp_err_t jetkvm_virtual_media_export_open(",
            "esp_err_t jetkvm_virtual_media_delete_file("),
    section(ota, "static bool auto_update_due(", "static void ota_task("),
    section(ota, "esp_err_t jetkvm_ota_try_update(", "bool jetkvm_ota_side_download_begin("),
    re.sub(r'^#include ".*"$', '', handler, flags=re.M),
])
with tempfile.TemporaryDirectory() as work:
    Path(work, "production.inc").write_text(production)
    binary = Path(work, "test")
    subprocess.run(["cc", "-std=c11", "-D_DEFAULT_SOURCE", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", work, "-I", vm,
                    "-I", vm / "include", Path(__file__).with_suffix(".c"),
                    "-o", binary], check=True)
    subprocess.run([binary], check=True)
