#!/usr/bin/env python3
"""Run the screenshot size plan, padding, fingerprint, still check and JPEG
size patch."""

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

/* What the PPA and the encoder need, and the largest scale that fits. */
static void check_plan(uint16_t fw, uint16_t fh, uint16_t x, uint16_t y,
                       uint16_t w, uint16_t h)
{
    video_screenshot_plan_t p;
    bool ok = video_screenshot_plan(fw, fh, x, y, w, h, &p);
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
    assert(p.width <= 1280 && p.height <= 720);
    assert(p.encode_width % 16 == 0 && p.encode_height % 16 == 0);
    assert(p.encode_width <= 1280 && p.encode_height <= 720);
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
           VIDEO_SCREENSHOT_PICTURE_MAX_BYTES);
    if (k < 8) {
        assert((right - left) * (k + 1) / 8 > 1280 ||
               (bottom - top) * (k + 1) / 8 > 720);
    }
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

    video_screenshot_plan_t p;
    assert(video_screenshot_plan(1920, 1080, 101, 51, 99, 49, &p));
    assert(p.source_x == 100 && p.source_y == 50);
    assert(p.source_width == 100 && p.source_height == 50);
    assert(p.scale_eighths == 8 && p.width == 100 && p.height == 50);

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
        srand(1234 + (unsigned)f);
        for (int i = 0; i < 20000; i++) {
            uint16_t x = (uint16_t)(rand() % (fw + 8));
            uint16_t y = (uint16_t)(rand() % (fh + 8));
            uint16_t w = (uint16_t)(rand() % (fw + 8));
            uint16_t h = (uint16_t)(rand() % (fh + 8));
            check_plan(fw, fh, x, y, w, h);
        }
    }
    for (unsigned w = 2; w <= 2600; w++) {
        check_plan(2600, 1500, 0, 0, (uint16_t)w, (uint16_t)(w * 9 / 16 + 1));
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

enum { SW = 1200, SH = 670, SEW = 1200, SEH = 672 };
static uint8_t scene[SEW * SEH * 3 / 2];
static uint8_t shown[sizeof(scene)];
static jetkvm_video_screenshot_settle_t still;
static uint8_t means[VIDEO_SCREENSHOT_MEANS_MAX_BYTES];

static void add_luma(unsigned x, unsigned y, unsigned w, unsigned h,
                     int levels)
{
    for (unsigned j = y; j < y + h; j++) {
        for (unsigned i = x; i < x + w; i++) {
            scene[j * SEW * 3 / 2 + i / 2 * 3 + 1 + i % 2] += levels;
        }
    }
}

/* The noise has the sizes that a Mini measured after the PPA for a 1080p
 * source with random dither of one level: 39% of the luma samples change by
 * 1 level, 2.4% by 2, 0.4% by 3 and 0.2% by 4; 28% of the chroma samples
 * change by 1 and 1.7% by 2. */
static bool probe(bool noise)
{
    memcpy(shown, scene, sizeof(shown));
    for (size_t i = 0; noise && i < sizeof(shown); i++) {
        const int roll = rand() % 1000;
        const int size = i % 3 == 0 ? (roll < 17) + (roll < 297) :
            (roll < 2) + (roll < 6) + (roll < 30) + (roll < 419);
        shown[i] += rand() % 2 ? size : -size;
    }
    video_screenshot_pad(shown, SW, SH, SEW, SEH);
    return video_screenshot_still(
        &still, means, shown, SEW, SEH,
        video_screenshot_fingerprint(shown, SW, SH, SEW));
}

static void new_scene(void)
{
    memset(&still, 0, sizeof(still));
    memset(scene, 128, sizeof(scene));
    for (unsigned x = 0; x < SEW; x++) {
        add_luma(x, 0, 1, SEH, (int)(x * 100 / SEW) - 88);
    }
}

static void expect_moving(const char *change)
{
    if (probe(true)) {
        fprintf(stderr, "still right after this change: %s\n", change);
        abort();
    }
}

static void test_still(void)
{
    srand(11);
    new_scene();
    assert(!probe(false));
    assert(probe(false));

    for (int run = 0; run < 5; run++) {
        new_scene();
        assert(!probe(true));
        assert(!probe(true));
        assert(probe(true));
    }

    /* Each change comes when the next probe would find the picture still. */
    for (unsigned offset = 0; offset < 8; offset++) {
        const unsigned x = 400 + offset, y = 200 + offset;
        new_scene();
        assert(!probe(true));
        assert(!probe(true));
        add_luma(x, y, 1, 14, 40);
        expect_moving("a caret one pixel wide");
        assert(!probe(true));
        add_luma(x + 30, y, 6, 1, 60);
        add_luma(x + 33, y + 1, 1, 9, 60);
        expect_moving("a character");
        assert(!probe(true));
        for (unsigned i = 0; i < 12; i++) {
            add_luma(x + 60, y + i, 1 + i / 2, 1, 70);
        }
        expect_moving("a mouse pointer");
        assert(!probe(true));
        for (unsigned row = 0; row < 16; row++) {
            for (unsigned i = 0; i < 8; i++) {
                scene[(y + 50 + row) * SEW * 3 / 2 + (x / 2 + i) * 3] += 30;
            }
        }
        expect_moving("another colour of the same luma");
        assert(!probe(true));
        assert(probe(true));
    }

    new_scene();
    for (int i = 0; i < 12; i++) {
        expect_moving("a fade of 2 levels per probe");
        add_luma(300, 300, 200, 100, 2);
    }

    new_scene();
    assert(!probe(false));
    assert(!video_screenshot_still(&still, means, shown, SEW, SEH - 16,
                                   still.fingerprint));

    memset(&still, 0, sizeof(still));
    assert(!video_screenshot_still(&still, NULL, shown, SEW, SEH, 1));
    assert(!video_screenshot_still(&still, NULL, shown, SEW, SEH, 2));
    assert(video_screenshot_still(&still, NULL, shown, SEW, SEH, 2));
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

int main(void)
{
    test_plan();
    test_pad();
    test_fingerprint();
    test_still();
    test_jpeg_set_size();
    puts("screenshot: fit to 1280x720 in eighths, even crops, MCU encode "
         "size, edge padding, fingerprint, still check, SOF0 size: PASS");
}
'''

with tempfile.TemporaryDirectory(prefix="video-screenshot-geometry-") as directory:
    path = Path(directory)
    (path / "test.c").write_text(TEST)
    subprocess.run([
        "cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
        "-I", str(component), "-I", str(component / "include"),
        str(path / "test.c"), "-o", str(path / "test"),
    ], check=True)
    subprocess.run([str(path / "test")], check=True)
