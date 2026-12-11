#!/usr/bin/env python3
from pathlib import Path
import subprocess
import tempfile

components = Path(__file__).resolve().parents[2]
video = (components / 'jetkvm_video/jetkvm_video.c').read_text()
transport = (components / 'webrtc_transport/webrtc_transport.c').read_text()


def function(source, signature):
    start = source.index(signature)
    pos = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[start:pos]


code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
''' + '\n'.join((
    function(video, 'static uint8_t h264_nominal_fps('),
    function(video, 'static uint8_t capture_frame_divisor('),
    function(video, 'static uint8_t h264_mode_fps('),
    function(transport, 'static bool supported_mode('),
)) + r'''
static const uint16_t sizes[][2] = {
    {640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 800},
    {1280, 1024}, {1366, 768}, {1440, 900}, {1600, 900}, {1680, 1050},
    {1920, 1080},
};
int main(void) {
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        const uint16_t w = sizes[i][0], h = sizes[i][1];
        for (uint16_t fps = 23; fps <= 61; fps++) {
            if (supported_mode(w, h, fps)) {
                assert(capture_frame_divisor(w, h, fps) == 1);
                assert(h264_mode_fps(w, h, fps) == fps || (fps >= 28 && fps <= 32));
            }
        }
        for (uint16_t fps = 50; fps <= 61; fps++) {
            if (!supported_mode(w, h, h264_mode_fps(w, h, fps))) {
                fprintf(stderr, "%ux%u@%u is refused\n", w, h, fps);
                return 1;
            }
        }
    }
    assert(h264_mode_fps(1920, 1080, 60) == 30);
    assert(h264_mode_fps(1920, 1080, 30) == 30);
    for (uint16_t fps = 28; fps <= 32; fps++) {
        assert(capture_frame_divisor(1920, 1080, fps) == 1);
        assert(h264_mode_fps(1920, 1080, fps) == 30);
    }
    assert(h264_mode_fps(1280, 720, 60) == 60);
    return 0;
}
'''
with tempfile.TemporaryDirectory() as directory:
    p = Path(directory)
    (p / 'test.c').write_text(code)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    str(p / 'test.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
print('Source modes above the encoder pixel rate encode at half rate: PASS')
