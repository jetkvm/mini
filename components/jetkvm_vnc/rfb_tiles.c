#include "rfb_tiles.h"

#include <string.h>

#define PACKED_PALETTE_MAX 16U
#define RLE_PALETTE_FLAG 128U

uint32_t rfb_tile_hash(const uint8_t *pixels, size_t stride, unsigned x, unsigned y,
                       unsigned width, unsigned height)
{
    const size_t bytes = (size_t)width * 3U / 2U;
    uint32_t hash = 2166136261U;
    for (unsigned row = 0; row < height; ++row) {
        const uint8_t *line = pixels + (size_t)(y + row) * stride + (size_t)x * 3U / 2U;
        size_t at = 0;
        for (; at + 4U <= bytes; at += 4U) {
            uint32_t word;
            memcpy(&word, line + at, sizeof(word));
            hash = (hash ^ word) * 16777619U;
            hash ^= hash >> 15;
        }
        for (; at < bytes; ++at) {
            hash = (hash ^ line[at]) * 16777619U;
        }
    }
    return hash;
}

static inline uint32_t clamp8(int32_t value)
{
    return value < 0 ? 0U : value > 255 ? 255U : (uint32_t)value;
}

void rfb_tile_rgb(const uint8_t *pixels, size_t stride, unsigned x, unsigned y,
                  unsigned width, unsigned height, uint32_t *rgb)
{
    for (unsigned row = 0; row < height; ++row) {
        const unsigned line_number = y + row;
        const uint8_t *u = pixels + (size_t)(line_number & ~1U) * stride + (size_t)x * 3U / 2U;
        const uint8_t *v = u + stride;
        const uint8_t *luma = pixels + (size_t)line_number * stride + (size_t)x * 3U / 2U + 1U;
        for (unsigned column = 0; column < width; column += 2U) {
            const int32_t d = (int32_t)*u - 128;
            const int32_t e = (int32_t)*v - 128;
            const int32_t red = 409 * e + 128;
            const int32_t green = -100 * d - 208 * e + 128;
            const int32_t blue = 516 * d + 128;
            for (unsigned i = 0; i < 2U && column + i < width; ++i) {
                const int32_t c = 298 * ((int32_t)luma[i] - 16);
                *rgb++ = clamp8((c + red) >> 8) << 16 | clamp8((c + green) >> 8) << 8 |
                         clamp8((c + blue) >> 8);
            }
            u += 3;
            v += 3;
            luma += 3;
        }
    }
}

typedef struct {
    const rfb_pixel_format_t *format;
    unsigned bytes;
    /* The first of the sent bytes in the pixel's memory order. */
    unsigned skip;
} writer_t;

static uint32_t to_client(const rfb_pixel_format_t *format, uint32_t rgb)
{
    const uint32_t red = rgb >> 16;
    const uint32_t green = rgb >> 8 & 0xffU;
    const uint32_t blue = rgb & 0xffU;
    if (format->red_max == 255U && format->green_max == 255U && format->blue_max == 255U) {
        return red << format->red_shift | green << format->green_shift |
               blue << format->blue_shift;
    }
    return red * format->red_max / 255U << format->red_shift |
           green * format->green_max / 255U << format->green_shift |
           blue * format->blue_max / 255U << format->blue_shift;
}

static inline uint8_t *put_pixel(const writer_t *writer, uint8_t *output, uint32_t rgb)
{
    const rfb_pixel_format_t *format = writer->format;
    const uint32_t value = to_client(format, rgb);
    const unsigned whole = format->bits_per_pixel / 8U;
    for (unsigned i = 0; i < writer->bytes; ++i) {
        const unsigned at = writer->skip + i;
        *output++ = (uint8_t)(value >> 8U * (format->big_endian ? whole - 1U - at : at));
    }
    return output;
}

/* ZRLE leaves out the unused byte of a 32-bit pixel (RFC 6143, 7.7.5). */
static writer_t cpixel_writer(const rfb_pixel_format_t *format)
{
    writer_t writer = {.format = format, .bytes = format->bits_per_pixel / 8U};
    if (format->bits_per_pixel != 32U || format->depth > 24U) {
        return writer;
    }
    const uint32_t used = (uint32_t)format->red_max << format->red_shift |
                          (uint32_t)format->green_max << format->green_shift |
                          (uint32_t)format->blue_max << format->blue_shift;
    if ((used & 0xff000000U) == 0U) {
        writer.bytes = 3;
        writer.skip = format->big_endian ? 1U : 0U;
    } else if ((used & 0x000000ffU) == 0U) {
        writer.bytes = 3;
        writer.skip = format->big_endian ? 0U : 1U;
    }
    return writer;
}

static unsigned palette_slot(const rfb_palette_t *palette, uint32_t color)
{
    unsigned slot = (color * 2654435761U) >> 24;
    while (palette->slot_index[slot] != 0xffU && palette->slot_color[slot] != color) {
        slot = (slot + 1U) % RFB_PALETTE_SLOTS;
    }
    return slot;
}

static void palette_add(rfb_palette_t *palette, uint32_t color)
{
    if (palette->count > RFB_PALETTE_MAX) {
        return;
    }
    const unsigned slot = palette_slot(palette, color);
    if (palette->slot_index[slot] != 0xffU) {
        return;
    }
    if (palette->count == RFB_PALETTE_MAX) {
        palette->count = RFB_PALETTE_MAX + 1U;
        return;
    }
    palette->slot_color[slot] = color;
    palette->slot_index[slot] = (uint8_t)palette->count;
    palette->colors[palette->count++] = color;
}

static uint8_t *put_run_length(uint8_t *output, size_t length)
{
    size_t rest = length - 1U;
    for (; rest >= 255U; rest -= 255U) {
        *output++ = 255;
    }
    *output++ = (uint8_t)rest;
    return output;
}

static size_t run_end(const uint32_t *rgb, size_t at, size_t pixels)
{
    const uint32_t color = rgb[at];
    while (++at < pixels && rgb[at] == color) {
    }
    return at;
}

static uint8_t *put_packed(const rfb_palette_t *palette, const uint32_t *rgb,
                           unsigned width, unsigned height, uint8_t *output)
{
    const unsigned bits = palette->count <= 2U ? 1U : palette->count <= 4U ? 2U : 4U;
    for (unsigned row = 0; row < height; ++row) {
        unsigned filled = 0;
        unsigned byte = 0;
        for (unsigned column = 0; column < width; ++column) {
            byte = byte << bits | palette->slot_index[palette_slot(palette, *rgb++)];
            filled += bits;
            if (filled == 8U) {
                *output++ = (uint8_t)byte;
                filled = 0;
                byte = 0;
            }
        }
        if (filled != 0U) {
            *output++ = (uint8_t)(byte << (8U - filled));
        }
    }
    return output;
}

static uint8_t *put_zrle_tile(const uint32_t *rgb, unsigned width, unsigned height,
                              const rfb_pixel_format_t *format, rfb_palette_t *palette,
                              uint8_t *output)
{
    const writer_t writer = cpixel_writer(format);
    const size_t pixels = (size_t)width * height;
    memset(palette->slot_index, 0xff, sizeof(palette->slot_index));
    palette->count = 0;
    size_t plain_rle = 0;
    size_t palette_rle = 0;
    for (size_t at = 0; at < pixels;) {
        const size_t end = run_end(rgb, at, pixels);
        const size_t length_bytes = (end - at - 1U) / 255U + 1U;
        palette_add(palette, rgb[at]);
        plain_rle += writer.bytes + length_bytes;
        palette_rle += end - at == 1U ? 1U : 1U + length_bytes;
        at = end;
    }
    if (palette->count == 1U) {
        *output++ = 1;
        return put_pixel(&writer, output, rgb[0]);
    }
    const size_t raw = pixels * writer.bytes;
    const size_t colors = (size_t)palette->count * writer.bytes;
    size_t best = raw < plain_rle ? raw : plain_rle;
    if (palette->count <= PACKED_PALETTE_MAX) {
        const unsigned bits = palette->count <= 2U ? 1U : palette->count <= 4U ? 2U : 4U;
        const size_t packed = colors + (size_t)height * ((width * bits + 7U) / 8U);
        if (packed < best && packed <= colors + palette_rle) {
            *output++ = (uint8_t)palette->count;
            for (unsigned i = 0; i < palette->count; ++i) {
                output = put_pixel(&writer, output, palette->colors[i]);
            }
            return put_packed(palette, rgb, width, height, output);
        }
    }
    if (palette->count <= RFB_PALETTE_MAX && colors + palette_rle < best) {
        *output++ = (uint8_t)(RLE_PALETTE_FLAG + palette->count);
        for (unsigned i = 0; i < palette->count; ++i) {
            output = put_pixel(&writer, output, palette->colors[i]);
        }
        for (size_t at = 0; at < pixels;) {
            const size_t end = run_end(rgb, at, pixels);
            const uint8_t index = palette->slot_index[palette_slot(palette, rgb[at])];
            if (end - at == 1U) {
                *output++ = index;
            } else {
                *output++ = index | RLE_PALETTE_FLAG;
                output = put_run_length(output, end - at);
            }
            at = end;
        }
        return output;
    }
    if (plain_rle < raw) {
        *output++ = RLE_PALETTE_FLAG;
        for (size_t at = 0; at < pixels;) {
            const size_t end = run_end(rgb, at, pixels);
            output = put_pixel(&writer, output, rgb[at]);
            output = put_run_length(output, end - at);
            at = end;
        }
        return output;
    }
    *output++ = 0;
    for (size_t at = 0; at < pixels; ++at) {
        output = put_pixel(&writer, output, rgb[at]);
    }
    return output;
}

size_t rfb_tile_encode(const uint32_t *rgb, unsigned x, unsigned y, unsigned width,
                       unsigned height, const rfb_pixel_format_t *format, bool zrle,
                       bool *zlib_started, rfb_palette_t *scratch, uint8_t *output)
{
    uint8_t *at = rfb_put_rectangle(output, (uint16_t)x, (uint16_t)y, (uint16_t)width,
                                    (uint16_t)height,
                                    zrle ? RFB_ENCODING_ZRLE : RFB_ENCODING_RAW);
    if (!zrle) {
        const writer_t writer = {.format = format, .bytes = format->bits_per_pixel / 8U};
        for (size_t i = 0; i < (size_t)width * height; ++i) {
            at = put_pixel(&writer, at, rgb[i]);
        }
        return (size_t)(at - output);
    }
    uint8_t *const length = at;
    at += 4;
    if (!*zlib_started) {
        *at++ = 0x78;
        *at++ = 0x01;
        *zlib_started = true;
    }
    uint8_t *const block = at;
    at = put_zrle_tile(rgb, width, height, format, scratch, block + 5);
    const size_t stored = (size_t)(at - block) - 5U;
    block[0] = 0;
    block[1] = (uint8_t)stored;
    block[2] = (uint8_t)(stored >> 8);
    block[3] = (uint8_t)~block[1];
    block[4] = (uint8_t)~block[2];
    rfb_put32(length, (uint32_t)(at - length - 4));
    return (size_t)(at - output);
}
