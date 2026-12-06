#include "jetkvm_camera.h"

#include <string.h>

static uint16_t read_u16(const uint8_t *bytes)
{
    return (uint16_t)((bytes[0] << 8) | bytes[1]);
}

static bool start_of_frame(uint8_t marker)
{
    return marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 &&
           marker != 0xc8 && marker != 0xcc;
}

bool jetkvm_camera_jpeg_size(const uint8_t *jpeg, size_t size,
                             uint16_t *width, uint16_t *height)
{
    if (!jpeg || size < 4 || jpeg[0] != 0xff || jpeg[1] != 0xd8) {
        return false;
    }
    size_t at = 2;
    while (at + 4 <= size) {
        if (jpeg[at] != 0xff) {
            return false;
        }
        const uint8_t marker = jpeg[at + 1];
        if (marker == 0xff) {
            ++at;
            continue;
        }
        if (marker == 0xd8 || marker == 0x01 ||
            (marker >= 0xd0 && marker <= 0xd7)) {
            at += 2;
            continue;
        }
        if (marker == 0xd9 || marker == 0xda) {
            return false;
        }
        const size_t length = read_u16(jpeg + at + 2);
        if (length < 2 || at + 2 + length > size) {
            return false;
        }
        if (start_of_frame(marker)) {
            if (length < 7) {
                return false;
            }
            *height = read_u16(jpeg + at + 5);
            *width = read_u16(jpeg + at + 7);
            return *width > 0 && *height > 0;
        }
        at += 2 + length;
    }
    return false;
}

/* The luminance Huffman tables of ITU-T T.81 Annex K. The black frame uses
 * them for the chrominance too. */
static const uint8_t DC_CODE_COUNTS[16] = {
    0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
};
static const uint8_t DC_VALUES[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t AC_CODE_COUNTS[16] = {
    0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d,
};
static const uint8_t AC_VALUES[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06,
    0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08,
    0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75,
    0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3,
    0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9,
    0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4,
    0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};

/* Every quantization value. A block of luminance 0 has the DC coefficient
 * -1024, which is -64 after quantization. */
#define QUANTIZATION 16U

/* With the tables above, in a scan whose blocks have no AC coefficients:
 * a DC difference of 0 is the code 00, the end of block is 1010, and the DC
 * difference -64 is the code 11110 of its 7-bit category and then 0111111. */
#define FLAT_BLOCK_BITS 0x0aU
#define FLAT_BLOCK_LENGTH 6U
#define BLACK_BLOCK_BITS 0xf3faU
#define BLACK_BLOCK_LENGTH 16U
/* 4:2:0: four luminance blocks and two chrominance blocks of 16x16 pixels. */
#define UNIT_PIXELS 16U
#define UNIT_BLOCKS 6U

typedef struct {
    uint8_t *bytes;
    size_t capacity;
    size_t length;
    uint32_t bits;
    unsigned bit_count;
} writer_t;

static void put(writer_t *writer, const uint8_t *bytes, size_t count)
{
    if (writer->length <= writer->capacity &&
        count <= writer->capacity - writer->length) {
        memcpy(writer->bytes + writer->length, bytes, count);
    }
    /* A length past the capacity marks the overflow. */
    writer->length += count;
}

static void put_u8(writer_t *writer, uint8_t byte)
{
    put(writer, &byte, 1);
}

static void put_u16(writer_t *writer, uint16_t value)
{
    const uint8_t bytes[2] = {(uint8_t)(value >> 8), (uint8_t)value};
    put(writer, bytes, sizeof(bytes));
}

static void put_marker(writer_t *writer, uint8_t marker, uint16_t payload)
{
    put_u8(writer, 0xff);
    put_u8(writer, marker);
    put_u16(writer, (uint16_t)(payload + 2U));
}

/* Entropy-coded bits: a 0xff byte is followed by a zero byte. */
static void put_bits(writer_t *writer, uint32_t bits, unsigned count)
{
    writer->bits = (writer->bits << count) | bits;
    writer->bit_count += count;
    while (writer->bit_count >= 8U) {
        writer->bit_count -= 8U;
        const uint8_t byte = (uint8_t)(writer->bits >> writer->bit_count);
        put_u8(writer, byte);
        if (byte == 0xff) {
            put_u8(writer, 0);
        }
    }
}

size_t jetkvm_camera_black_jpeg(uint8_t *destination, size_t capacity,
                                uint16_t width, uint16_t height)
{
    writer_t writer = {.bytes = destination, .capacity = capacity};

    put_u8(&writer, 0xff);
    put_u8(&writer, 0xd8);

    put_marker(&writer, 0xdb, 1 + 64);
    put_u8(&writer, 0);
    for (unsigned i = 0; i < 64; ++i) {
        put_u8(&writer, QUANTIZATION);
    }

    put_marker(&writer, 0xc0, 6 + 3 * 3);
    put_u8(&writer, 8);
    put_u16(&writer, height);
    put_u16(&writer, width);
    put_u8(&writer, 3);
    static const uint8_t components[3][3] = {
        {1, 0x22, 0}, {2, 0x11, 0}, {3, 0x11, 0},
    };
    put(&writer, &components[0][0], sizeof(components));

    put_marker(&writer, 0xc4, 1 + sizeof(DC_CODE_COUNTS) + sizeof(DC_VALUES));
    put_u8(&writer, 0x00);
    put(&writer, DC_CODE_COUNTS, sizeof(DC_CODE_COUNTS));
    put(&writer, DC_VALUES, sizeof(DC_VALUES));

    put_marker(&writer, 0xc4, 1 + sizeof(AC_CODE_COUNTS) + sizeof(AC_VALUES));
    put_u8(&writer, 0x10);
    put(&writer, AC_CODE_COUNTS, sizeof(AC_CODE_COUNTS));
    put(&writer, AC_VALUES, sizeof(AC_VALUES));

    put_marker(&writer, 0xda, 1 + 3 * 2 + 3);
    static const uint8_t scan[] = {3, 1, 0x00, 2, 0x00, 3, 0x00, 0, 63, 0};
    put(&writer, scan, sizeof(scan));

    /* Only the first luminance block has a DC difference: every later block
     * of a component repeats the value of the one before. */
    const uint32_t units = ((width + UNIT_PIXELS - 1U) / UNIT_PIXELS) *
                           ((height + UNIT_PIXELS - 1U) / UNIT_PIXELS);
    put_bits(&writer, BLACK_BLOCK_BITS, BLACK_BLOCK_LENGTH);
    for (uint32_t block = 1; block < units * UNIT_BLOCKS; ++block) {
        put_bits(&writer, FLAT_BLOCK_BITS, FLAT_BLOCK_LENGTH);
    }
    if (writer.bit_count != 0U) {
        const unsigned padding = 8U - writer.bit_count;
        put_bits(&writer, (1U << padding) - 1U, padding);
    }

    put_u8(&writer, 0xff);
    put_u8(&writer, 0xd9);
    return writer.length <= capacity ? writer.length : 0;
}
