#!/usr/bin/env python3
from pathlib import Path
import re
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


table = video[video.index('static const tc358743_capture_candidate_t s_candidates[] = {'):]
table = table[:table.index('\n};\n')]
candidates = []
for entry in re.findall(r'\n    \{\n(.*?)\n    \},', table, re.S):
    fields = dict(re.findall(r'\.(\w+) = ([^,]+),', entry))
    candidates.append('{%s, %s, %s, %s}' % (fields['data_lane_num'], fields['output_rgb888'],
                                             fields['lane_bps'],
                                             fields.get('lt7911exs', 'false')))
assert len(candidates) > 4

code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define HDMI_DEBUG_ASSUME_1080P30 0
typedef struct {
    uint16_t width, height, frame_width, frame_height, fps;
} tc358743_timings_t;
typedef struct {
    uint8_t data_lane_num;
    bool output_rgb888;
    uint32_t lane_bps;
    bool lt7911exs;
} tc358743_capture_candidate_t;
static bool s_lt7911exs;
static bool tc_bridge_is_lt7911exs(void) { return s_lt7911exs; }
static const tc358743_capture_candidate_t s_candidates[] = {
''' + ',\n'.join(candidates) + r'''
};
''' + '\n'.join((
    function(video, 'static uint8_t h264_nominal_fps('),
    function(video, 'static uint8_t capture_frame_divisor('),
    function(video, 'static uint8_t h264_mode_fps('),
    function(video, 'static bool tc_candidate_supports_mode('),
    function(transport, 'static bool supported_mode('),
)) + r'''
static bool any_candidate(const tc358743_timings_t *mode, bool high_rate) {
    for (unsigned i = 0; i < sizeof(s_candidates) / sizeof(s_candidates[0]); i++) {
        if (tc_candidate_supports_mode(&s_candidates[i], mode, high_rate)) return true;
    }
    return false;
}
static const uint16_t sizes[][2] = {
    {640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 800},
    {1280, 1024}, {1366, 768}, {1440, 900}, {1600, 900}, {1680, 1050},
    {1920, 1080},
};
int main(void) {
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        const uint16_t w = sizes[i][0], h = sizes[i][1];
        for (uint16_t fps = 23; fps <= 61; fps++) {
            assert(capture_frame_divisor(w, h, fps, false) == 1);
            assert(h264_mode_fps(w, h, fps, false) == h264_nominal_fps(w, h, fps));
            if (supported_mode(w, h, fps)) {
                assert(capture_frame_divisor(w, h, fps, true) == 1);
                assert(h264_mode_fps(w, h, fps, true) == h264_mode_fps(w, h, fps, false));
            }
        }
        for (uint16_t fps = 50; fps <= 61; fps++) {
            if (!supported_mode(w, h, h264_mode_fps(w, h, fps, true))) {
                fprintf(stderr, "%ux%u@%u is refused with high rate\n", w, h, fps);
                return 1;
            }
        }
    }
    for (uint16_t fps = 50; fps <= 61; fps++) {
        assert(!supported_mode(1920, 1080, h264_mode_fps(1920, 1080, fps, false)));
        assert(!supported_mode(1280, 1024, h264_mode_fps(1280, 1024, fps, false)));
    }
    assert(h264_mode_fps(1920, 1080, 60, true) == 30);
    assert(h264_mode_fps(1920, 1080, 30, true) == 30);
    for (uint16_t fps = 28; fps <= 32; fps++) {
        assert(capture_frame_divisor(1920, 1080, fps, true) == 1);
        assert(h264_mode_fps(1920, 1080, fps, true) == 30);
    }
    assert(h264_mode_fps(1280, 720, 60, true) == 60);

    const tc358743_timings_t m1080p60 = {1920, 1080, 2200, 1125, 60};
    const tc358743_timings_t m1080p30 = {1920, 1080, 2200, 1125, 30};
    assert(!any_candidate(&m1080p60, false));
    assert(any_candidate(&m1080p60, true));
    assert(any_candidate(&m1080p30, false));
    for (unsigned i = 0; i < sizeof(s_candidates) / sizeof(s_candidates[0]); i++) {
        if (s_candidates[i].lane_bps > 1000000000U) {
            assert(!tc_candidate_supports_mode(&s_candidates[i], &m1080p30, false));
        }
        assert(!s_candidates[i].lt7911exs ||
               !tc_candidate_supports_mode(&s_candidates[i], &m1080p30, false));
    }

    s_lt7911exs = true;
    unsigned carries_1080p30 = 0;
    for (unsigned i = 0; i < sizeof(s_candidates) / sizeof(s_candidates[0]); i++) {
        if (tc_candidate_supports_mode(&s_candidates[i], &m1080p30, false)) {
            assert(s_candidates[i].lt7911exs);
            carries_1080p30++;
        }
    }
    assert(carries_1080p30 == 1);
    assert(!any_candidate(&m1080p60, true));
    return 0;
}
'''
with tempfile.TemporaryDirectory() as directory:
    p = Path(directory)
    (p / 'test.c').write_text(code)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    str(p / 'test.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
print('High-rate capture only when forced, at half rate: PASS')
