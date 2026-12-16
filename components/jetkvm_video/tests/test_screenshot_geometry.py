#!/usr/bin/env python3
"""Run the screenshot size plan, padding, fingerprint and JPEG size patch."""

from pathlib import Path
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]

TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "video_screenshot_geometry.h"

static void expect_view(uint16_t w, uint16_t h, unsigned eighths,
                        unsigned width, unsigned height,
                        unsigned encode_width, unsigned encode_height)
{
    video_screenshot_plan_t plan;
    assert(video_screenshot_plan(w, h, 0, 0, 0, 0, &plan));
    assert(plan.source_x == 0 && plan.source_y == 0);
    assert(plan.scale_eighths == eighths);
    assert(plan.width == width && plan.height == height);
    assert(plan.encode_width == encode_width &&
           plan.encode_height == encode_height);
}

static void expect_view_for(uint16_t w, uint16_t h, uint16_t max_w,
                            uint16_t max_h, unsigned eighths,
                            unsigned source_width, unsigned source_height,
                            unsigned width, unsigned height,
                            unsigned encode_width, unsigned encode_height)
{
    video_screenshot_plan_t plan;
    assert(video_screenshot_plan_for(w, h, 0, 0, 0, 0, max_w, max_h, &plan));
    assert(plan.source_x == 0 && plan.source_y == 0);
    assert(plan.source_width == source_width &&
           plan.source_height == source_height);
    assert(plan.scale_eighths == eighths);
    assert(plan.width == width && plan.height == height);
    assert(plan.encode_width == encode_width &&
           plan.encode_height == encode_height);
}

/* What the PPA and the encoder need, and the largest scale that fits. */
static void check_plan_for(uint16_t fw, uint16_t fh, uint16_t x, uint16_t y,
                           uint16_t w, uint16_t h, uint16_t max_w,
                           uint16_t max_h)
{
    video_screenshot_plan_t p;
    bool ok = video_screenshot_plan_for(fw, fh, x, y, w, h, max_w, max_h, &p);
    const unsigned limit_w = max_w ? max_w : VIDEO_SCREENSHOT_MAX_WIDTH;
    const unsigned limit_h = max_h ? max_h : VIDEO_SCREENSHOT_MAX_HEIGHT;
    if (w != 0 && (h == 0 || x + w > fw || y + h > fh)) {
        assert(!ok);
        return;
    }
    unsigned left = w ? (x & ~1u) : 0;
    unsigned top = w ? (y & ~1u) : 0;
    unsigned right = w ? ((x + w + 1u) & ~1u) : (fw & ~1u);
    unsigned bottom = w ? ((y + h + 1u) & ~1u) : (fh & ~1u);
    right = right < (fw & ~1u) ? right : (fw & ~1u);
    bottom = bottom < (fh & ~1u) ? bottom : (fh & ~1u);
    if (right >= left + 16 && bottom >= top + 16) {
        assert(ok);
    }
    if (!ok) {
        return;
    }
    const unsigned k = p.scale_eighths;
    assert(k >= 1 && k <= 8);
    assert(p.source_x % 2 == 0 && p.source_y % 2 == 0);
    assert(p.source_width % 2 == 0 && p.source_height % 2 == 0);
    assert(p.source_x + p.source_width <= fw);
    assert(p.source_y + p.source_height <= fh);
    if (w != 0) {
        assert(p.source_x <= x && p.source_y <= y);
        assert(p.source_x + 1 >= x && p.source_y + 1 >= y);
        /* The end loses less than one block of the PPA. */
        assert(p.source_x + p.source_width + 16 > x + w ||
               p.source_x + p.source_width + 16u > (fw & ~1u));
    }
    assert(p.width % 2 == 0 && p.height % 2 == 0);
    assert(p.width >= 2 && p.height >= 2);
    assert(p.width <= limit_w && p.height <= limit_h);
    assert(p.encode_width % 16 == 0 && p.encode_height % 16 == 0);
    assert(p.encode_width <= limit_w && p.encode_height <= limit_h);
    assert(p.width <= p.encode_width && p.encode_width - p.width < 16);
    assert(p.height <= p.encode_height && p.encode_height - p.height < 16);
    const unsigned sw = p.source_width * k / 8, sh = p.source_height * k / 8;
    assert((sw & ~1u) == p.width && (sh & ~1u) == p.height);
    assert(sw <= p.encode_width && sh <= p.encode_height);
    /* The PPA hangs on a last block that scales to an odd or fractional
     * size. */
    assert(p.source_width % 16 * k % 16 == 0);
    assert(p.source_height % 16 * k % 16 == 0);
    assert((size_t)p.encode_width * p.encode_height * 3 / 2 <=
           (size_t)limit_w * limit_h * 3 / 2);
    if (k < 8) {
        assert((right - left) * (k + 1) / 8 > limit_w ||
               (bottom - top) * (k + 1) / 8 > limit_h);
    }
}

static void check_plan(uint16_t fw, uint16_t fh, uint16_t x, uint16_t y,
                       uint16_t w, uint16_t h)
{
    check_plan_for(fw, fh, x, y, w, h, VIDEO_SCREENSHOT_MAX_WIDTH,
                   VIDEO_SCREENSHOT_MAX_HEIGHT);
}

static void test_plan(void)
{
    expect_view(1920, 1080, 5, 1200, 670, 1200, 672);
    expect_view(1366, 768, 7, 1190, 672, 1200, 672);
    expect_view(1280, 720, 8, 1280, 720, 1280, 720);
    expect_view(1024, 768, 7, 896, 672, 896, 672);
    expect_view(800, 600, 8, 800, 600, 800, 608);
    expect_view(640, 480, 8, 640, 480, 640, 480);
    expect_view(3840, 2160, 2, 960, 540, 960, 544);

    expect_view_for(1920, 1080, VIDEO_SCREENSHOT_FULL_MAX_WIDTH,
                    VIDEO_SCREENSHOT_FULL_MAX_HEIGHT, 8, 1920, 1080,
                    1920, 1080, 1920, 1088);
    expect_view_for(2560, 1440, VIDEO_SCREENSHOT_FULL_MAX_WIDTH,
                    VIDEO_SCREENSHOT_FULL_MAX_HEIGHT, 6, 2560, 1440,
                    1920, 1080, 1920, 1088);
    expect_view_for(3840, 2160, VIDEO_SCREENSHOT_FULL_MAX_WIDTH,
                    VIDEO_SCREENSHOT_FULL_MAX_HEIGHT, 4, 3840, 2160,
                    1920, 1080, 1920, 1088);
    expect_view_for(1920, 1200, VIDEO_SCREENSHOT_FULL_MAX_WIDTH,
                    VIDEO_SCREENSHOT_FULL_MAX_HEIGHT, 8, 1920, 1200,
                    1920, 1200, 1920, 1200);
    expect_view_for(1920, 1080, 0, 0, 5, 1920, 1072, 1200, 670, 1200, 672);

    video_screenshot_plan_t p;
    assert(video_screenshot_plan(1920, 1080, 101, 51, 99, 49, &p));
    assert(p.source_x == 100 && p.source_y == 50);
    assert(p.source_width == 100 && p.source_height == 50);
    assert(p.scale_eighths == 8 && p.width == 100 && p.height == 50);

    assert(video_screenshot_plan_for(1920, 1080, 100, 50, 1600, 900,
                                     VIDEO_SCREENSHOT_FULL_MAX_WIDTH,
                                     VIDEO_SCREENSHOT_FULL_MAX_HEIGHT, &p));
    assert(p.scale_eighths == 8 && p.source_width == 1600 &&
           p.source_height == 900 && p.width == 1600 && p.height == 900 &&
           p.encode_width == 1600 && p.encode_height == 912);

    assert(!video_screenshot_plan(1920, 1080, 1900, 0, 21, 10, &p));
    assert(!video_screenshot_plan(1920, 1080, 0, 1070, 10, 11, &p));
    assert(!video_screenshot_plan(1920, 1080, 10, 10, 10, 0, &p));
    assert(video_screenshot_plan(1920, 1080, 1919, 0, 1, 10, &p));
    assert(p.source_x == 1918 && p.source_width == 2);
    assert(!video_screenshot_plan(1921, 1080, 1920, 0, 1, 10, &p));
    assert(video_screenshot_plan(1920, 1080, 1918, 1078, 2, 2, &p));
    assert(p.width == 2 && p.height == 2);

    static const uint16_t frames[][2] = {
        {1920, 1080}, {1280, 720}, {1024, 768}, {800, 600}, {1366, 768},
        {1440, 900}, {1680, 1050}, {1920, 1200}, {2560, 1440}, {720, 400},
        {1282, 722}, {1298, 738}, {3840, 2160}, {641, 481},
    };
    for (size_t f = 0; f < sizeof(frames) / sizeof(frames[0]); f++) {
        const uint16_t fw = frames[f][0], fh = frames[f][1];
        check_plan(fw, fh, 0, 0, 0, 0);
        check_plan_for(fw, fh, 0, 0, 0, 0, VIDEO_SCREENSHOT_FULL_MAX_WIDTH,
                       VIDEO_SCREENSHOT_FULL_MAX_HEIGHT);
        srand(1234 + (unsigned)f);
        for (int i = 0; i < 20000; i++) {
            uint16_t x = (uint16_t)(rand() % (fw + 8));
            uint16_t y = (uint16_t)(rand() % (fh + 8));
            uint16_t w = (uint16_t)(rand() % (fw + 8));
            uint16_t h = (uint16_t)(rand() % (fh + 8));
            check_plan(fw, fh, x, y, w, h);
            check_plan_for(fw, fh, x, y, w, h, VIDEO_SCREENSHOT_FULL_MAX_WIDTH,
                           VIDEO_SCREENSHOT_FULL_MAX_HEIGHT);
        }
    }
    for (unsigned w = 2; w <= 2600; w++) {
        check_plan(2600, 1500, 0, 0, (uint16_t)w, (uint16_t)(w * 9 / 16 + 1));
        check_plan_for(2600, 1500, 0, 0, (uint16_t)w,
                       (uint16_t)(w * 9 / 16 + 1),
                       VIDEO_SCREENSHOT_FULL_MAX_WIDTH,
                       VIDEO_SCREENSHOT_FULL_MAX_HEIGHT);
    }
}

static void test_pad(void)
{
    enum { W = 6, H = 4, EW = 16, EH = 16, LINE = EW * 3 / 2 };
    static uint8_t pixels[LINE * EH];
    memset(pixels, 0xee, sizeof(pixels));
    for (int row = 0; row < H; row++) {
        for (int at = 0; at < W * 3 / 2; at++) {
            pixels[row * LINE + at] = (uint8_t)(row * 16 + at);
        }
    }
    video_screenshot_pad(pixels, W, H, EW, EH);
    for (int row = 0; row < EH; row++) {
        const int src = row < H ? row : H - 2 + (row & 1);
        const uint8_t *line = pixels + row * LINE;
        for (int at = 0; at < LINE; at++) {
            uint8_t want;
            if (at < W * 3 / 2) {
                want = (uint8_t)(src * 16 + at);
            } else if (at % 3 == 0) {
                want = (uint8_t)(src * 16 + (W / 2 - 1) * 3);
            } else {
                want = (uint8_t)(src * 16 + (W / 2 - 1) * 3 + 2);
            }
            assert(line[at] == want);
        }
    }
}

static void test_fingerprint(void)
{
    enum { W = 1200, H = 674, EW = 1200, EH = 688 };
    const size_t bytes = (size_t)EW * EH * 3 / 2;
    uint8_t *a = aligned_alloc(64, (bytes + 63) & ~(size_t)63);
    assert(a);
    srand(7);
    for (size_t i = 0; i < bytes; i++) a[i] = (uint8_t)rand();
    const uint32_t base = video_screenshot_fingerprint(a, W, H, EW);
    video_screenshot_pad(a, W, H, EW, EH);
    assert(video_screenshot_fingerprint(a, W, H, EW) == base);
    for (int i = 0; i < 2000; i++) {
        const size_t at = ((size_t)rand() % H) * EW * 3 / 2 +
                          (size_t)rand() % (W * 3 / 2);
        const uint8_t old = a[at];
        a[at] = (uint8_t)(old ^ (1u << (rand() % 8)));
        assert(video_screenshot_fingerprint(a, W, H, EW) != base);
        a[at] = old;
    }
    free(a);

    enum { NW = 902, NEW = 912 };
    uint8_t *b = aligned_alloc(64, 8192);
    memset(b, 0x10, (size_t)NEW * 4 * 3 / 2);
    const uint32_t odd = video_screenshot_fingerprint(b, NW, 4, NEW);
    b[NW * 3 / 2 - 1] ^= 1;
    assert(video_screenshot_fingerprint(b, NW, 4, NEW) != odd);
    b[NW * 3 / 2 - 1] ^= 1;
    b[NW * 3 / 2] ^= 1;
    assert(video_screenshot_fingerprint(b, NW, 4, NEW) == odd);
    free(b);
}

static void test_jpeg_set_size(void)
{
    uint8_t jpeg[] = {
        0xff, 0xd8,
        0xff, 0xe0, 0x00, 0x04, 0xff, 0xc0,
        0xff, 0xdb, 0x00, 0x06, 0x00, 0xff, 0xc0, 0x11,
        0xff, 0xc0, 0x00, 0x11, 0x08, 0x02, 0xb0, 0x04, 0xb0, 0x03,
        0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01,
        0xff, 0xda, 0x00, 0x04, 0x00, 0x00,
        0x12, 0x34, 0xff, 0xd9,
    };
    uint8_t before[sizeof(jpeg)];
    memcpy(before, jpeg, sizeof(jpeg));
    assert(video_screenshot_jpeg_set_size(jpeg, sizeof(jpeg), 1200, 674) ==
           sizeof(jpeg) - 4);
    for (size_t i = 0; i < sizeof(jpeg); i++) {
        if (i >= 21 && i <= 24) continue;
        assert(jpeg[i] == before[i]);
    }
    assert(jpeg[21] == 0x02 && jpeg[22] == 0xa2);
    assert(jpeg[23] == 0x04 && jpeg[24] == 0xb0);

    uint8_t no_sof[] = {0xff, 0xd8, 0xff, 0xdb, 0x00, 0x04, 0xff, 0xc0,
                        0xff, 0xda, 0x00, 0x02};
    assert(video_screenshot_jpeg_set_size(no_sof, sizeof(no_sof), 2, 2) == 0);
    assert(video_screenshot_jpeg_set_size(jpeg, 30, 2, 2) == 0);
    uint8_t no_soi[] = {0x00, 0xd8, 0xff, 0xc0};
    assert(video_screenshot_jpeg_set_size(no_soi, sizeof(no_soi), 2, 2) == 0);
}

static void fill_oyuv(uint8_t *pixels, uint32_t w, uint32_t h, uint32_t ew,
                      uint32_t eh, uint8_t y, uint8_t c)
{
    const size_t line = (size_t)ew * 3U / 2U;
    memset(pixels, 0xaa, line * eh);
    for (uint32_t row = 0; row < h; row++) {
        uint8_t *dst = pixels + (size_t)row * line;
        for (uint32_t p = 0; p < w / 2U; p++) {
            dst[3U * p] = c;
            dst[3U * p + 1U] = y;
            dst[3U * p + 2U] = y;
        }
    }
}

static void test_luma_signature(void)
{
    uint8_t sig_a[VIDEO_SCREENSHOT_SIG_CELLS];
    uint8_t sig_b[VIDEO_SCREENSHOT_SIG_CELLS];

    /* 1200x670 frame with 1200x672 encode dimensions (1080p default view). */
    enum { W = 1200, H = 670, EW = 1200, EH = 672, LINE = EW * 3 / 2 };
    uint8_t *frame_a = malloc((size_t)LINE * EH);
    uint8_t *frame_b = malloc((size_t)LINE * EH);
    assert(frame_a && frame_b);

    fill_oyuv(frame_a, W, H, EW, EH, 100, 128);
    memcpy(frame_b, frame_a, (size_t)LINE * EH);
    video_screenshot_luma_signature(frame_a, W, H, EW, sig_a);
    video_screenshot_luma_signature(frame_b, W, H, EW, sig_b);
    assert(sig_a[0] == 100 && sig_a[VIDEO_SCREENSHOT_SIG_CELLS - 1] == 100);
    assert(video_screenshot_luma_diff_permille(sig_a, sig_b) == 0);

    /* +/-2 luma noise is below per-cell delta threshold. */
    for (uint32_t row = 0; row < H; row++) {
        uint8_t *dst = frame_b + (size_t)row * LINE;
        for (uint32_t p = 0; p < W / 2U; p++) {
            dst[3U * p + 1U] = (uint8_t)(100 + ((row + p) % 2 ? 2 : -2));
            dst[3U * p + 2U] = (uint8_t)(100 + ((row + p) % 2 ? -2 : 2));
        }
    }
    video_screenshot_luma_signature(frame_b, W, H, EW, sig_b);
    assert(video_screenshot_luma_diff_permille(sig_a, sig_b) == 0);

    /* Padding rows past height and padding bytes past width are ignored. */
    memcpy(frame_b, frame_a, (size_t)LINE * EH);
    memset(frame_b + (size_t)H * LINE, 0xff, (size_t)(EH - H) * LINE);
    video_screenshot_luma_signature(frame_b, W, H, EW, sig_b);
    assert(memcmp(sig_a, sig_b, sizeof(sig_a)) == 0);
    assert(video_screenshot_luma_diff_permille(sig_a, sig_b) == 0);

    /* Partial UI change in top-left quadrant (~25% of cells). */
    memcpy(frame_b, frame_a, (size_t)LINE * EH);
    for (uint32_t row = 0; row < H / 2U; row++) {
        uint8_t *dst = frame_b + (size_t)row * LINE;
        for (uint32_t p = 0; p < W / 4U; p++) {
            dst[3U * p + 1U] = 220;
            dst[3U * p + 2U] = 220;
        }
    }
    video_screenshot_luma_signature(frame_b, W, H, EW, sig_b);
    const uint32_t quad_diff = video_screenshot_luma_diff_permille(sig_a, sig_b);
    assert(quad_diff >= 200 && quad_diff <= 300);

    /* Single-cell change reports at least 1 permille. */
    memcpy(sig_b, sig_a, sizeof(sig_a));
    sig_b[0] = (uint8_t)(sig_a[0] + VIDEO_SCREENSHOT_SIG_CELL_DELTA);
    assert(video_screenshot_luma_diff_permille(sig_a, sig_b) >= 1);
    sig_b[0] = (uint8_t)(sig_a[0] + VIDEO_SCREENSHOT_SIG_CELL_DELTA - 1U);
    assert(video_screenshot_luma_diff_permille(sig_a, sig_b) == 0);

    /* Full inversion reports 1000 permille. */
    fill_oyuv(frame_a, W, H, EW, EH, 0, 128);
    fill_oyuv(frame_b, W, H, EW, EH, 255, 128);
    video_screenshot_luma_signature(frame_a, W, H, EW, sig_a);
    video_screenshot_luma_signature(frame_b, W, H, EW, sig_b);
    assert(video_screenshot_luma_diff_permille(sig_a, sig_b) == 1000);

    free(frame_a);
    free(frame_b);

    /* Tiny frames (2x2 and 6x4) with horizontal and vertical padding. */
    enum { TEW = 16, TEH = 16, TLINE = TEW * 3 / 2 };
    uint8_t tiny_a[TLINE * TEH];
    uint8_t tiny_b[TLINE * TEH];

    fill_oyuv(tiny_a, 2, 2, TEW, TEH, 40, 10);
    fill_oyuv(tiny_b, 2, 2, TEW, TEH, 40, 240);
    for (uint32_t row = 0; row < TEH; row++) {
        for (uint32_t x = 3; x < TLINE; x++) {
            tiny_b[row * TLINE + x] = 0xff;
        }
    }
    video_screenshot_luma_signature(tiny_a, 2, 2, TEW, sig_a);
    video_screenshot_luma_signature(tiny_b, 2, 2, TEW, sig_b);
    assert(sig_a[0] == 40 && sig_a[VIDEO_SCREENSHOT_SIG_CELLS - 1] == 40);
    assert(video_screenshot_luma_diff_permille(sig_a, sig_b) == 0);

    fill_oyuv(tiny_b, 2, 2, TEW, TEH, 200, 128);
    video_screenshot_luma_signature(tiny_b, 2, 2, TEW, sig_b);
    assert(video_screenshot_luma_diff_permille(sig_a, sig_b) == 1000);

    fill_oyuv(tiny_a, 6, 4, TEW, TEH, 80, 128);
    memcpy(tiny_b, tiny_a, sizeof(tiny_a));
    tiny_b[0 * TLINE + 1] = 240;
    tiny_b[0 * TLINE + 2] = 240;
    video_screenshot_luma_signature(tiny_a, 6, 4, TEW, sig_a);
    video_screenshot_luma_signature(tiny_b, 6, 4, TEW, sig_b);
    const uint32_t small_diff =
        video_screenshot_luma_diff_permille(sig_a, sig_b);
    assert(small_diff > 0 && small_diff < 1000);
}

int main(void)
{
    test_plan();
    test_pad();
    test_fingerprint();
    test_jpeg_set_size();
    test_luma_signature();
    puts("screenshot: fit to 1280x720 in eighths, even crops, MCU encode "
         "size, edge padding, fingerprint, SOF0 size, luma signature: PASS");
}
'''

with tempfile.TemporaryDirectory(prefix="video-screenshot-geometry-") as directory:
    path = Path(directory)
    (path / "test.c").write_text(TEST)
    subprocess.run([
        "cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
        "-I", str(component), str(path / "test.c"), "-o", str(path / "test"),
    ], check=True)
    subprocess.run([str(path / "test")], check=True)
