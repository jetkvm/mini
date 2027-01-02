#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rfb_auth.h"
#include "rfb_codec.h"
#include "rfb_keys.h"
#include "rfb_tiles.h"

static void test_auth(void)
{
    const uint8_t key[8] = {0x13, 0x34, 0x57, 0x79, 0x9b, 0xbc, 0xdf, 0xf1};
    const uint8_t input[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
    const uint8_t expected[8] = {0x85, 0xe8, 0x13, 0x54, 0x0f, 0x0a, 0xb4, 0x05};
    uint8_t output[8];
    rfb_des_encrypt(key, input, output);
    assert(memcmp(output, expected, sizeof(expected)) == 0);

    /* From openssl's des-ecb with the bits of each byte of "passwd" reversed. */
    uint8_t challenge[RFB_CHALLENGE_BYTES];
    for (size_t i = 0; i < sizeof(challenge); ++i) {
        challenge[i] = (uint8_t)i;
    }
    uint8_t response[RFB_CHALLENGE_BYTES] = {
        0xe8, 0x39, 0x9b, 0x58, 0x57, 0x1e, 0x87, 0xed,
        0x84, 0x45, 0xc8, 0x71, 0x6b, 0x6d, 0xd9, 0x45,
    };
    assert(rfb_auth_check("passwd", challenge, response));
    assert(!rfb_auth_check("passwc", challenge, response));
    assert(!rfb_auth_check("", challenge, response));
    response[15] ^= 1U;
    assert(!rfb_auth_check("passwd", challenge, response));

    assert(rfb_password_valid("a") && rfb_password_valid("12345 ~8"));
    assert(!rfb_password_valid("") && !rfb_password_valid("123456789"));
    assert(!rfb_password_valid("\xc3\xa5") && !rfb_password_valid("a\n"));
}

static unsigned version(const char *text)
{
    return rfb_parse_version((const uint8_t *)text);
}

static rfb_mode_t mode(const int32_t *list, size_t count, const rfb_pixel_format_t *format)
{
    rfb_encodings_t encodings = {0};
    for (size_t i = 0; i < count; ++i) {
        rfb_add_encoding(&encodings, list[i]);
    }
    return rfb_choose_mode(&encodings, format);
}
#define MODE(format, ...) mode((const int32_t[]) {__VA_ARGS__}, \
    sizeof((const int32_t[]) {__VA_ARGS__}) / sizeof(int32_t), format)

static void test_codec(void)
{
    assert(version("RFB 003.008\n") == 8 && version("RFB 003.889\n") == 8);
    assert(version("RFB 003.007\n") == 7 && version("RFB 003.003\n") == 3);
    assert(version("RFB 003.005\n") == 3 && version("RFB 004.000\n") == 0);
    assert(version("GET / HTTP/1") == 0);

    uint8_t bytes[RFB_PIXEL_FORMAT_BYTES];
    rfb_pixel_format_t format;
    rfb_put_pixel_format(bytes, &rfb_server_pixel_format);
    assert(rfb_parse_pixel_format(bytes, &format));
    assert(format.bits_per_pixel == 32 && format.red_shift == 16 && format.blue_max == 255);
    bytes[3] = 0;
    assert(!rfb_parse_pixel_format(bytes, &format));
    bytes[3] = 1;
    bytes[0] = 24;
    assert(!rfb_parse_pixel_format(bytes, &format));
    bytes[0] = 8;
    assert(rfb_parse_pixel_format(bytes, &format));

    const rfb_pixel_format_t *full = &rfb_server_pixel_format;
    assert(MODE(full, 50, 7, -24) == RFB_MODE_H264);
    assert(MODE(full, 7, 50, -24) == RFB_MODE_JPEG);
    assert(MODE(full, 7, 50) == RFB_MODE_H264);
    assert(MODE(&format, 7, 16, -24) == RFB_MODE_ZRLE);
    assert(MODE(full, 7, 16) == RFB_MODE_ZRLE);
    assert(MODE(full, 5, 1, 0) == RFB_MODE_RAW);

    uint8_t header[RFB_FRAME_HEADER_MAX];
    assert(rfb_put_jpeg_header(header, 1920, 1080, 127) == 18 && header[17] == 127);
    assert(header[3] == 1 && rfb_get16(header + 8) == 1920 && rfb_get16(header + 10) == 1080);
    assert(rfb_get32(header + 12) == 7 && header[16] == 0x90);
    assert(rfb_put_jpeg_header(header, 1920, 1080, 128) == 19);
    assert(header[17] == 0x80 && header[18] == 1);
    assert(rfb_put_jpeg_header(header, 1920, 1080, 0x3fffU + 1U) == 20);
    assert(header[17] == 0x80 && header[18] == 0x80 && header[19] == 1);
    assert(rfb_put_h264_header(header, 1280, 720, 300000, true) == 24);
    assert(rfb_get32(header + 12) == 50 && rfb_get32(header + 16) == 300000);
    assert(rfb_get32(header + 20) == 1);
}

static uint32_t read_pixel(const uint8_t **at, unsigned bytes)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) {
        value |= (uint32_t)*(*at)++ << 8U * i;
    }
    return value;
}

static size_t read_length(const uint8_t **at)
{
    size_t length = 1;
    while (**at == 255U) {
        length += *(*at)++;
    }
    return length + *(*at)++;
}

static unsigned decode(const uint8_t *data, size_t size, bool first, unsigned width,
                       unsigned height, unsigned bytes, uint32_t *pixels)
{
    assert(rfb_get32(data + 8) == 16);
    const uint8_t *at = data + 12;
    assert(rfb_get32(at) == size - 16U);
    at += 4;
    if (first) {
        assert((at[0] << 8 | at[1]) % 31 == 0 && (at[0] & 0xf) == 8);
        at += 2;
    }
    const size_t stored = (size_t)(at[1] | at[2] << 8);
    assert(at[0] == 0 && (stored ^ 0xffffU) == (size_t)(at[3] | at[4] << 8));
    at += 5;
    assert(at + stored == data + size);
    const unsigned type = *at++;
    uint32_t palette[127];
    const unsigned colors = type > 128U ? type - 128U : type < 17U ? type : 0U;
    for (unsigned i = 0; i < colors; ++i) {
        palette[i] = read_pixel(&at, bytes);
    }
    const size_t count = (size_t)width * height;
    size_t done = 0;
    if (type == 0U) {
        while (done < count) {
            pixels[done++] = read_pixel(&at, bytes);
        }
    } else if (type == 1U) {
        while (done < count) {
            pixels[done++] = palette[0];
        }
    } else if (type <= 16U) {
        const unsigned bits = type == 2U ? 1U : type <= 4U ? 2U : 4U;
        for (unsigned y = 0; y < height; ++y) {
            unsigned left = 0;
            for (unsigned x = 0; x < width; ++x) {
                left = left == 0U ? 8U : left;
                left -= bits;
                pixels[done++] = palette[*at >> left & ((1U << bits) - 1U)];
                at += left == 0U;
            }
            at += left != 0U;
        }
    } else {
        while (done < count) {
            size_t length = 1;
            uint32_t color;
            if (type == 128U) {
                color = read_pixel(&at, bytes);
                length = read_length(&at);
            } else {
                const unsigned index = *at++;
                color = palette[index & 127U];
                length = index >= 128U ? read_length(&at) : 1U;
            }
            assert(done + length <= count);
            while (length-- != 0U) {
                pixels[done++] = color;
            }
        }
    }
    assert(at == data + size);
    return type;
}

static unsigned tile_type(const uint32_t *rgb, unsigned width, unsigned height)
{
    static uint8_t output[RFB_TILE_MAX_BYTES];
    static uint32_t pixels[RFB_TILE_PIXELS];
    static rfb_palette_t scratch;
    bool started = false;
    size_t size = rfb_tile_encode(rgb, 64, 128, width, height, &rfb_server_pixel_format, true,
                                  &started, &scratch, output);
    assert(started && size <= sizeof(output));
    const unsigned type = decode(output, size, true, width, height, 3, pixels);
    assert(memcmp(pixels, rgb, (size_t)width * height * 4U) == 0);
    size = rfb_tile_encode(rgb, 64, 128, width, height, &rfb_server_pixel_format, true,
                           &started, &scratch, output);
    assert(decode(output, size, false, width, height, 3, pixels) == type);
    return type;
}

static void test_tiles(void)
{
    static uint32_t rgb[RFB_TILE_PIXELS];
    for (size_t i = 0; i < RFB_TILE_PIXELS; ++i) {
        rgb[i] = 0x123456;
    }
    assert(tile_type(rgb, 64, 64) == 1);
    srand(1);
    const unsigned noisy[] = {2, 3, 4, 5, 16};
    for (size_t n = 0; n < sizeof(noisy) / sizeof(noisy[0]); ++n) {
        for (size_t i = 0; i < RFB_TILE_PIXELS; ++i) {
            rgb[i] = (i < noisy[n] ? i : (unsigned)rand() % noisy[n]) * 0x010203U;
        }
        assert(tile_type(rgb, 64, 64) == noisy[n]);
        assert(tile_type(rgb, 61, 33) == noisy[n]);
    }
    for (size_t i = 0; i < RFB_TILE_PIXELS; ++i) {
        rgb[i] = i / 700U % 3U;
    }
    assert(tile_type(rgb, 64, 64) == 128U + 3U);
    for (size_t i = 0; i < RFB_TILE_PIXELS; ++i) {
        rgb[i] = (unsigned)rand() % 100U;
    }
    assert(tile_type(rgb, 64, 64) == 128U + 100U);
    for (size_t i = 0; i < RFB_TILE_PIXELS; ++i) {
        rgb[i] = i / 8U;
    }
    assert(tile_type(rgb, 64, 64) == 128);
    for (size_t i = 0; i < RFB_TILE_PIXELS; ++i) {
        rgb[i] = (unsigned)rand() & 0xffffffU;
    }
    assert(tile_type(rgb, 64, 64) == 0);
    assert(tile_type(rgb, 1, 1) == 1);

    const rfb_pixel_format_t rgb565 = {
        .bits_per_pixel = 16, .depth = 16, .true_color = true,
        .red_max = 31, .green_max = 63, .blue_max = 31, .red_shift = 11, .green_shift = 5,
    };
    uint8_t output[64];
    rfb_palette_t scratch;
    bool started = true;
    const uint32_t color[2] = {0xff8000, 0xff8000};
    size_t size = rfb_tile_encode(color, 0, 0, 2, 1, &rgb565, true, &started, &scratch, output);
    uint32_t pixels[2];
    assert(decode(output, size, false, 2, 1, 2, pixels) == 1);
    assert(pixels[0] == (31U << 11 | 31U << 5));

    rfb_pixel_format_t big = rfb_server_pixel_format;
    big.big_endian = true;
    size = rfb_tile_encode(color, 3, 4, 2, 1, &big, false, &started, &scratch, output);
    const uint8_t raw[] = {0, 3, 0, 4, 0, 2, 0, 1, 0, 0, 0, 0,
                           0, 0xff, 0x80, 0, 0, 0xff, 0x80, 0};
    assert(size == sizeof(raw) && memcmp(output, raw, size) == 0);
}

static void test_colors(void)
{
    enum { WIDTH = 128, HEIGHT = 66, STRIDE = WIDTH * 3 / 2 };
    static uint8_t picture[STRIDE * HEIGHT];
    static uint32_t rgb[RFB_TILE_PIXELS];
    for (size_t y = 0; y < HEIGHT; ++y) {
        for (size_t x = 0; x < WIDTH; x += 2U) {
            uint8_t *pair = picture + y * STRIDE + x * 3U / 2U;
            pair[0] = x < 64U ? 128U : y % 2U == 0U ? 90U : 240U;
            pair[1] = x < 64U ? 235U : 81U;
            pair[2] = x < 64U ? 16U : 81U;
        }
    }
    rfb_tile_rgb(picture, STRIDE, 0, 0, 64, 64, rgb);
    assert(rgb[0] == 0xffffff && rgb[1] == 0 && rgb[64] == 0xffffff);
    rfb_tile_rgb(picture, STRIDE, 64, 64, 64, 2, rgb);
    for (size_t i = 0; i < 128U; ++i) {
        assert((rgb[i] >> 16) >= 0xfdU && (rgb[i] & 0xffffU) == 0U);
    }
    const uint32_t hash = rfb_tile_hash(picture, STRIDE, 64, 0, 64, 64);
    picture[STRIDE * 63 + STRIDE - 1U] ^= 1U;
    assert(rfb_tile_hash(picture, STRIDE, 64, 0, 64, 64) != hash);
    const uint32_t left = rfb_tile_hash(picture, STRIDE, 0, 0, 64, 64);
    picture[STRIDE * 63 + STRIDE - 1U] ^= 1U;
    assert(rfb_tile_hash(picture, STRIDE, 0, 0, 64, 64) == left);
}

static rfb_keyboard_t s_keyboard;
static rfb_key_report_t s_reports[RFB_KEY_REPORTS_MAX];

static size_t key(const char *layout, bool down, uint32_t keysym)
{
    return rfb_keyboard_keysym(&s_keyboard, down, keysym, jetkvm_keyboard_layout_find(layout),
                               false, s_reports);
}

static void expect(size_t index, uint8_t modifier, uint8_t usage)
{
    assert(s_reports[index].modifier == modifier && s_reports[index].keys[0] == usage);
}

static void test_keys(void)
{
    assert(key("en-US", true, 'a') == 1);
    expect(0, 0, 0x04);
    assert(key("en-US", true, 'a') == 0);
    assert(key("en-US", false, 'a') == 1);
    expect(0, 0, 0);

    assert(key("en-US", true, 0xffe1) == 1);
    expect(0, 0x02, 0);
    assert(key("en-US", true, 'A') == 1);
    expect(0, 0x02, 0x04);
    assert(key("en-US", false, 0xffe1) == 0);
    assert(key("en-US", false, 'a') == 1);
    expect(0, 0, 0);

    assert(key("en-US", true, 0xffe3) == 1 && key("en-US", true, 'c') == 1);
    expect(0, 0x01, 0x06);
    assert(key("en-US", false, 'c') == 1 && key("en-US", false, 0xffe3) == 1);

    assert(key("de-DE", true, '@') == 1);
    expect(0, 0x40, 0x14);
    assert(key("de-DE", false, '@') == 1);
    assert(key("de-DE", true, 0xfe52) == 1);
    expect(0, 0, 0x35);
    assert(key("de-DE", false, 0xfe52) == 1);
    assert(key("de-DE", true, '^') == 4);
    expect(0, 0, 0x35);
    expect(1, 0, 0);
    expect(2, 0, 0x2c);
    expect(3, 0, 0);
    assert(key("de-DE", false, '^') == 0);
    assert(key("en-US", true, 0xfe52) == 0 && key("en-US", false, 0xfe52) == 0);

    assert(key("de-DE", true, 0x20ac) == 1);
    expect(0, 0x40, 0x08);
    assert(key("de-DE", false, 0x10020ac) == 1);

    size_t count = rfb_keyboard_keysym(&s_keyboard, true, 'a',
        jetkvm_keyboard_layout_find("en-US"), true, s_reports);
    assert(count == 1);
    expect(0, 0x02, 0x04);
    assert(key("en-US", false, 'a') == 1);

    assert(rfb_keyboard_scancode(&s_keyboard, true, 0xc8, s_reports, &count) && count == 1);
    expect(0, 0, 0x52);
    assert(rfb_keyboard_scancode(&s_keyboard, false, 0xc8, s_reports, &count) && count == 1);
    assert(!rfb_keyboard_scancode(&s_keyboard, true, 0, s_reports, &count));
    assert(!rfb_keyboard_scancode(&s_keyboard, true, 0xffffffff, s_reports, &count));

    for (uint32_t i = 0; i < 40U; ++i) {
        (void)key("en-US", true, 'a' + i % 26U);
        (void)key("de-DE", true, '^');
    }
    assert(s_keyboard.held_count == RFB_HELD_KEYS_MAX);
    for (uint32_t i = 0; i < 26U; ++i) {
        (void)key("en-US", false, 'a' + i);
    }
    assert(s_keyboard.held_count == 0);

    for (uint32_t i = 0; i < RFB_HELD_KEYS_MAX; ++i) {
        (void)key("en-US", true, 'a' + i);
    }
    assert(key("en-US", true, 'q') == 0 && key("en-US", false, 'q') == 0);
    for (uint32_t i = 0; i < RFB_HELD_KEYS_MAX - 1U; ++i) {
        (void)key("en-US", false, 'a' + i);
    }
    expect(0, 0, 0x13);

    for (uint32_t i = 0; i < RFB_HELD_KEYS_MAX; ++i) {
        (void)key("en-US", true, 'a' + i);
    }
    assert(key("en-US", true, 'q') == 0);
    (void)key("en-US", false, 'a');
    (void)key("en-US", true, 'q');
    assert(s_keyboard.held_count == RFB_HELD_KEYS_MAX);
    (void)key("en-US", false, 'q');
    for (uint32_t i = 1; i < RFB_HELD_KEYS_MAX; ++i) {
        (void)key("en-US", false, 'a' + i);
    }
    assert(s_keyboard.held_count == 0);
}

int main(void)
{
    test_auth();
    test_codec();
    test_tiles();
    test_colors();
    test_keys();
    puts("VNC formats, tiles and keys: OK");
    return 0;
}
