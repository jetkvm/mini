#include "rfb_codec.h"

#include <string.h>

#define TIGHT_JPEG 0x90U
#define H264_RESET_CONTEXT 1U

const rfb_pixel_format_t rfb_server_pixel_format = {
    .bits_per_pixel = 32,
    .depth = 24,
    .true_color = true,
    .red_max = 255,
    .green_max = 255,
    .blue_max = 255,
    .red_shift = 16,
    .green_shift = 8,
    .blue_shift = 0,
};

/* Above 80 the hardware's 4:2:0 JPEGs grow without looking better. */
static const uint8_t s_qualities[] = {30, 40, 50, 60, 70, 75, 80, 80, 80, 80};

unsigned rfb_parse_version(const uint8_t version[12])
{
    if (memcmp(version, "RFB 003.", 8) != 0 || version[11] != '\n') {
        return 0;
    }
    unsigned minor = 0;
    for (size_t i = 8; i < 11U; ++i) {
        if (version[i] < '0' || version[i] > '9') {
            return 0;
        }
        minor = minor * 10U + (unsigned)(version[i] - '0');
    }
    return minor >= 8U ? 8U : minor == 7U ? 7U : 3U;
}

void rfb_put_pixel_format(uint8_t output[RFB_PIXEL_FORMAT_BYTES],
                          const rfb_pixel_format_t *format)
{
    memset(output, 0, RFB_PIXEL_FORMAT_BYTES);
    output[0] = format->bits_per_pixel;
    output[1] = format->depth;
    output[2] = format->big_endian;
    output[3] = format->true_color;
    rfb_put16(output + 4, format->red_max);
    rfb_put16(output + 6, format->green_max);
    rfb_put16(output + 8, format->blue_max);
    output[10] = format->red_shift;
    output[11] = format->green_shift;
    output[12] = format->blue_shift;
}

bool rfb_parse_pixel_format(const uint8_t input[RFB_PIXEL_FORMAT_BYTES],
                            rfb_pixel_format_t *format)
{
    *format = (rfb_pixel_format_t) {
        .bits_per_pixel = input[0],
        .depth = input[1],
        .big_endian = input[2] != 0U,
        .true_color = input[3] != 0U,
        .red_max = rfb_get16(input + 4),
        .green_max = rfb_get16(input + 6),
        .blue_max = rfb_get16(input + 8),
        .red_shift = input[10],
        .green_shift = input[11],
        .blue_shift = input[12],
    };
    return (format->bits_per_pixel == 8U || format->bits_per_pixel == 16U ||
            format->bits_per_pixel == 32U) &&
           format->true_color && format->red_shift < 32U &&
           format->green_shift < 32U && format->blue_shift < 32U;
}

void rfb_add_encoding(rfb_encodings_t *encodings, int32_t encoding)
{
    switch (encoding) {
    case RFB_ENCODING_H264:
        encodings->h264 = true;
        encodings->h264_preferred = !encodings->tight;
        break;
    case RFB_ENCODING_TIGHT:
        encodings->tight = true;
        break;
    case RFB_ENCODING_ZRLE:
        encodings->zrle = true;
        break;
    case RFB_ENCODING_DESKTOP_SIZE:
        encodings->desktop_size = true;
        break;
    case RFB_ENCODING_EXTENDED_KEY:
        encodings->extended_key = true;
        break;
    case RFB_ENCODING_LED_STATE:
        encodings->led_state = true;
        break;
    default:
        if (encoding >= RFB_ENCODING_QUALITY_LOW &&
            encoding <= RFB_ENCODING_QUALITY_HIGH) {
            encodings->quality = s_qualities[encoding - RFB_ENCODING_QUALITY_LOW];
        }
        break;
    }
}

rfb_mode_t rfb_choose_mode(const rfb_encodings_t *encodings,
                           const rfb_pixel_format_t *format)
{
    const bool jpeg = encodings->tight && encodings->quality != 0U &&
                      format->bits_per_pixel > 8U;
    if (encodings->h264 && (encodings->h264_preferred || !jpeg)) {
        return RFB_MODE_H264;
    }
    if (jpeg) {
        return RFB_MODE_JPEG;
    }
    return encodings->zrle ? RFB_MODE_ZRLE : RFB_MODE_RAW;
}

uint8_t *rfb_put_update(uint8_t *output, uint16_t rectangles)
{
    output[0] = 0;
    output[1] = 0;
    return rfb_put16(output + 2, rectangles);
}

uint8_t *rfb_put_rectangle(uint8_t *output, uint16_t x, uint16_t y, uint16_t width,
                           uint16_t height, int32_t encoding)
{
    output = rfb_put16(output, x);
    output = rfb_put16(output, y);
    output = rfb_put16(output, width);
    output = rfb_put16(output, height);
    return rfb_put32(output, (uint32_t)encoding);
}

size_t rfb_put_jpeg_header(uint8_t output[RFB_FRAME_HEADER_MAX], uint16_t width,
                           uint16_t height, size_t size)
{
    uint8_t *at = rfb_put_update(output, 1);
    at = rfb_put_rectangle(at, 0, 0, width, height, RFB_ENCODING_TIGHT);
    *at++ = TIGHT_JPEG;
    *at++ = (uint8_t)((size & 0x7fU) | (size > 0x7fU ? 0x80U : 0U));
    if (size > 0x7fU) {
        *at++ = (uint8_t)((size >> 7 & 0x7fU) | (size > 0x3fffU ? 0x80U : 0U));
    }
    if (size > 0x3fffU) {
        *at++ = (uint8_t)(size >> 14);
    }
    return (size_t)(at - output);
}

size_t rfb_put_h264_header(uint8_t output[RFB_FRAME_HEADER_MAX], uint16_t width,
                           uint16_t height, size_t size, bool reset)
{
    uint8_t *at = rfb_put_update(output, 1);
    at = rfb_put_rectangle(at, 0, 0, width, height, RFB_ENCODING_H264);
    at = rfb_put32(at, (uint32_t)size);
    at = rfb_put32(at, reset ? H264_RESET_CONTEXT : 0U);
    return (size_t)(at - output);
}
