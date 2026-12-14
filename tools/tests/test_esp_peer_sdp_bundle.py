#!/usr/bin/env python3
"""The BUNDLE group of the source-built peer's answer leaves out rejected m-sections.

Builds third_party/esp_peer/src/core/sdp.c for this machine, writes answers with
it and reads back the SDP text.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PEER = ROOT / 'third_party/esp_peer'

# Each case writes one answer with mids 0 (video), 1 (audio) and 2 (data).
PROGRAM = r'''
#include <stdio.h>
#include <string.h>
#include "sdp.h"

static sdp_t sdp;

int main(int argc, char **argv)
{
    (void)argc;
    const char *reject = argv[1];
    sdp_create(&sdp, 1, 3);
    if (strchr(reject, 'v')) sdp_append_media_rejected(&sdp, "video", 0, 120);
    else sdp_append_h264(&sdp, 0, ESP_PEER_MEDIA_DIR_SEND_ONLY);
    if (strchr(reject, 'a')) sdp_append_media_rejected(&sdp, "audio", 1, 109);
    else sdp_append_pcma(&sdp, 1, ESP_PEER_MEDIA_DIR_SEND_RECV);
    if (strchr(reject, 'd')) sdp_append_datachannel_rejected(&sdp, 2);
    else sdp_append_datachannel(&sdp, 2, true);
    if ((size_t)sdp.filled != strlen(sdp.content)) return 2;
    fputs(sdp.content, stdout);
    return 0;
}
'''


def bundle_and_ports(sdp: str) -> tuple[list[str], dict[str, int]]:
    """The mids of the BUNDLE group, and the port of each m-section by mid."""
    lines = sdp.splitlines()
    groups = [line.split()[1:] for line in lines if line.startswith('a=group:BUNDLE')]
    ports, port = {}, None
    for line in lines:
        if line.startswith('m='):
            port = int(line.split()[1])
        elif line.startswith('a=mid:'):
            ports[line[len('a=mid:'):]] = port
    assert len(groups) == 1, groups
    return groups[0], ports


class EspPeerSdpBundleTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = tempfile.TemporaryDirectory()
        source = Path(cls.tmp.name) / 'main.c'
        source.write_text(PROGRAM)
        cls.binary = Path(cls.tmp.name) / 'sdp_bundle'
        subprocess.run(['cc', '-std=c11', '-Werror', '-fsanitize=address,undefined',
                        f'-I{PEER / "src/core"}', f'-I{PEER / "include"}',
                        str(PEER / 'src/core/sdp.c'), str(source), '-o', str(cls.binary)],
                       check=True)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def answer(self, reject: str) -> str:
        return subprocess.run([str(self.binary), reject], check=True,
                              capture_output=True, text=True).stdout

    def test_bundle_holds_exactly_the_accepted_mids(self) -> None:
        for reject in ('', 'v', 'a', 'd', 'va', 'vd'):
            with self.subTest(reject=reject):
                group, ports = bundle_and_ports(self.answer(reject))
                self.assertEqual(sorted(ports), ['0', '1', '2'])
                self.assertEqual(group, [mid for mid, port in sorted(ports.items()) if port != 0])

    def test_firefox_without_h264_gets_audio_and_data_bundled(self) -> None:
        group, ports = bundle_and_ports(self.answer('v'))
        self.assertEqual(ports['0'], 0)
        self.assertEqual(group, ['1', '2'])


if __name__ == '__main__':
    unittest.main()
