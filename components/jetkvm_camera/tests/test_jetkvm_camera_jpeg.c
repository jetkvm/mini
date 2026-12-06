#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jetkvm_camera.h"

#define BLACK_JPEG_MAX_BYTES (20U * 1024U)

static const struct {
    uint16_t width;
    uint16_t height;
} s_sizes[] = {
    {1280, 720},
    {640, 480},
    {640, 360},
    {100, 50},
    {1, 1},
};

static size_t black(uint8_t *jpeg, uint16_t width, uint16_t height)
{
    const size_t length = jetkvm_camera_black_jpeg(
        jpeg, BLACK_JPEG_MAX_BYTES, width, height);
    assert(length > 4U && length <= BLACK_JPEG_MAX_BYTES);
    assert(jpeg[0] == 0xff && jpeg[1] == 0xd8);
    assert(jpeg[length - 2U] == 0xff && jpeg[length - 1U] == 0xd9);
    return length;
}

static bool size_of(const uint8_t *jpeg, size_t length, uint16_t *width,
                    uint16_t *height)
{
    *width = 0;
    *height = 0;
    return jetkvm_camera_jpeg_size(jpeg, length, width, height);
}

static void test_black_jpeg_reports_its_size(void)
{
    static uint8_t jpeg[BLACK_JPEG_MAX_BYTES];
    for (size_t i = 0; i < sizeof(s_sizes) / sizeof(s_sizes[0]); ++i) {
        const size_t length = black(jpeg, s_sizes[i].width, s_sizes[i].height);
        uint16_t width;
        uint16_t height;
        assert(size_of(jpeg, length, &width, &height));
        assert(width == s_sizes[i].width && height == s_sizes[i].height);
    }
}

static void test_black_jpeg_respects_capacity(void)
{
    static uint8_t reference[BLACK_JPEG_MAX_BYTES];
    const size_t length = black(reference, 640, 360);
    const size_t capacities[] = {0, 1, 2, 3, 20, 100, length / 2U, length - 1U};
    for (size_t i = 0; i < sizeof(capacities) / sizeof(capacities[0]); ++i) {
        /* An exact allocation, so that the address sanitizer sees a write
         * past the capacity. */
        uint8_t *buffer = malloc(capacities[i] ? capacities[i] : 1U);
        assert(buffer);
        assert(jetkvm_camera_black_jpeg(buffer, capacities[i], 640, 360) == 0U);
        free(buffer);
    }
    uint8_t *exact = malloc(length);
    assert(exact);
    assert(jetkvm_camera_black_jpeg(exact, length, 640, 360) == length);
    assert(memcmp(exact, reference, length) == 0);
    free(exact);
}

static void test_malformed_jpeg_is_rejected(void)
{
    static uint8_t jpeg[BLACK_JPEG_MAX_BYTES];
    const size_t length = black(jpeg, 640, 480);
    uint16_t width;
    uint16_t height;

    assert(!size_of(NULL, length, &width, &height));
    assert(!size_of(jpeg, 0, &width, &height));
    assert(!size_of(jpeg, 3, &width, &height));

    /* The frame header follows the quantization table: 2 + 4 + 65 bytes. */
    const size_t sof = 2U + 4U + 65U;
    assert(jpeg[sof] == 0xff && jpeg[sof + 1U] == 0xc0);
    const size_t sof_end = sof + 2U + 17U;
    for (size_t prefix = 0; prefix < sof_end; ++prefix) {
        assert(!size_of(jpeg, prefix, &width, &height));
    }
    assert(size_of(jpeg, sof_end, &width, &height));
    assert(width == 640 && height == 480);

    uint8_t copy[BLACK_JPEG_MAX_BYTES];
    memcpy(copy, jpeg, length);
    copy[1] = 0xd9;
    assert(!size_of(copy, length, &width, &height));

    memcpy(copy, jpeg, length);
    copy[2] = 0x00;
    assert(!size_of(copy, length, &width, &height));

    /* A segment length below 2, and one past the end of the data. */
    memcpy(copy, jpeg, length);
    copy[4] = 0x00;
    copy[5] = 0x01;
    assert(!size_of(copy, length, &width, &height));
    copy[4] = 0xff;
    copy[5] = 0xff;
    assert(!size_of(copy, length, &width, &height));

    /* A frame header too short to hold the size. */
    memcpy(copy, jpeg, length);
    copy[sof + 2U] = 0x00;
    copy[sof + 3U] = 0x06;
    assert(!size_of(copy, length, &width, &height));

    /* Zero width or zero height. */
    memcpy(copy, jpeg, length);
    copy[sof + 7U] = 0x00;
    copy[sof + 8U] = 0x00;
    assert(!size_of(copy, length, &width, &height));
    memcpy(copy, jpeg, length);
    copy[sof + 5U] = 0x00;
    copy[sof + 6U] = 0x00;
    assert(!size_of(copy, length, &width, &height));

    /* The scan or the end of the image before any frame header. */
    memcpy(copy, jpeg, length);
    copy[3] = 0xda;
    assert(!size_of(copy, length, &width, &height));
    copy[3] = 0xd9;
    assert(!size_of(copy, length, &width, &height));
}

static void test_other_frame_types_and_fill_bytes(void)
{
    static uint8_t jpeg[BLACK_JPEG_MAX_BYTES];
    const size_t length = black(jpeg, 320, 240);
    const size_t sof = 2U + 4U + 65U;
    uint16_t width;
    uint16_t height;

    /* A progressive frame header carries the size in the same place. */
    jpeg[sof + 1U] = 0xc2;
    assert(size_of(jpeg, length, &width, &height));
    assert(width == 320 && height == 240);

    /* A Huffman table (0xc4) has a marker in the frame range but is not a
     * frame header: the size comes from the frame header after it. */
    jpeg[sof + 1U] = 0xc0;
    static uint8_t reordered[BLACK_JPEG_MAX_BYTES + 8U];
    const size_t dht = sof + 2U + 17U;
    assert(jpeg[dht] == 0xff && jpeg[dht + 1U] == 0xc4);
    const size_t dht_length = 2U + (size_t)((jpeg[dht + 2U] << 8) | jpeg[dht + 3U]);
    size_t at = 0;
    memcpy(reordered, jpeg, sof);
    at = sof;
    memcpy(reordered + at, jpeg + dht, dht_length);
    at += dht_length;
    memcpy(reordered + at, jpeg + sof, dht - sof);
    at += dht - sof;
    memcpy(reordered + at, jpeg + dht + dht_length, length - dht - dht_length);
    at += length - dht - dht_length;
    assert(at == length);
    assert(size_of(reordered, length, &width, &height));
    assert(width == 320 && height == 240);

    /* Fill bytes (0xff) may come before a marker. */
    reordered[0] = 0xff;
    reordered[1] = 0xd8;
    memmove(reordered + 4, jpeg + 2, length - 2U);
    reordered[2] = 0xff;
    reordered[3] = 0xff;
    assert(size_of(reordered, length + 2U, &width, &height));
    assert(width == 320 && height == 240);
}

static void write_black_frames(const char *directory)
{
    static uint8_t jpeg[BLACK_JPEG_MAX_BYTES];
    for (size_t i = 0; i < sizeof(s_sizes) / sizeof(s_sizes[0]); ++i) {
        const size_t length = black(jpeg, s_sizes[i].width, s_sizes[i].height);
        char path[512];
        assert(snprintf(path, sizeof(path), "%s/black-%ux%u.jpg", directory,
                        s_sizes[i].width, s_sizes[i].height) > 0);
        FILE *file = fopen(path, "wb");
        assert(file);
        assert(fwrite(jpeg, 1, length, file) == length);
        assert(fclose(file) == 0);
    }
}

int main(int argc, char **argv)
{
    test_black_jpeg_reports_its_size();
    test_black_jpeg_respects_capacity();
    test_malformed_jpeg_is_rejected();
    test_other_frame_types_and_fill_bytes();
    if (argc > 1) {
        write_black_frames(argv[1]);
    }
    puts("jetkvm_camera JPEG size and black frame: PASS");
    return 0;
}
