/* RFB wire formats without I/O (RFC 6143 and the community extensions). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RFB_ENCODING_RAW 0
#define RFB_ENCODING_TIGHT 7
#define RFB_ENCODING_ZRLE 16
#define RFB_ENCODING_H264 50
#define RFB_ENCODING_QUALITY_LOW (-32)
#define RFB_ENCODING_QUALITY_HIGH (-23)
#define RFB_ENCODING_DESKTOP_SIZE (-223)
#define RFB_ENCODING_EXTENDED_KEY (-258)
#define RFB_ENCODING_LED_STATE (-261)

#define RFB_PIXEL_FORMAT_BYTES 16U
#define RFB_UPDATE_HEADER_BYTES 4U
#define RFB_RECTANGLE_BYTES 12U
/* The longest header in front of a JPEG or H.264 frame. */
#define RFB_FRAME_HEADER_MAX (RFB_UPDATE_HEADER_BYTES + RFB_RECTANGLE_BYTES + 8U)
#define RFB_TIGHT_MAX_BYTES ((1U << 22) - 1U)

typedef struct {
    uint8_t bits_per_pixel;
    uint8_t depth;
    bool big_endian;
    bool true_color;
    uint16_t red_max;
    uint16_t green_max;
    uint16_t blue_max;
    uint8_t red_shift;
    uint8_t green_shift;
    uint8_t blue_shift;
} rfb_pixel_format_t;

extern const rfb_pixel_format_t rfb_server_pixel_format;

typedef enum {
    RFB_MODE_H264 = 0,
    RFB_MODE_JPEG,
    RFB_MODE_ZRLE,
    RFB_MODE_RAW,
} rfb_mode_t;

typedef struct {
    bool h264;
    /* H.264 stands before Tight in the viewer's list. */
    bool h264_preferred;
    bool tight;
    bool zrle;
    /* JPEG quality, or 0 when the viewer allows no JPEG. */
    uint8_t quality;
    bool desktop_size;
    bool extended_key;
    bool led_state;
} rfb_encodings_t;

static inline uint16_t rfb_get16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] << 8 | bytes[1]);
}

static inline uint32_t rfb_get32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
           (uint32_t)bytes[2] << 8 | bytes[3];
}

static inline uint8_t *rfb_put16(uint8_t *bytes, uint16_t value)
{
    bytes[0] = (uint8_t)(value >> 8);
    bytes[1] = (uint8_t)value;
    return bytes + 2;
}

static inline uint8_t *rfb_put32(uint8_t *bytes, uint32_t value)
{
    return rfb_put16(rfb_put16(bytes, (uint16_t)(value >> 16)), (uint16_t)value);
}

/* The minor version the viewer speaks: 3, 7 or 8; 0 for another protocol.
 * macOS Screen Sharing says 003.889 or 003.003. */
unsigned rfb_parse_version(const uint8_t version[12]);

void rfb_put_pixel_format(uint8_t output[RFB_PIXEL_FORMAT_BYTES],
                          const rfb_pixel_format_t *format);
/* False for a format this server does not send: a colour map, or a size
 * other than 8, 16 or 32 bits. */
bool rfb_parse_pixel_format(const uint8_t input[RFB_PIXEL_FORMAT_BYTES],
                            rfb_pixel_format_t *format);

/* Call for each entry of SetEncodings, in order, on a zeroed struct. */
void rfb_add_encoding(rfb_encodings_t *encodings, int32_t encoding);
rfb_mode_t rfb_choose_mode(const rfb_encodings_t *encodings,
                           const rfb_pixel_format_t *format);

uint8_t *rfb_put_update(uint8_t *output, uint16_t rectangles);
uint8_t *rfb_put_rectangle(uint8_t *output, uint16_t x, uint16_t y, uint16_t width,
                           uint16_t height, int32_t encoding);
/* One update with one frame of the whole screen. Returns the header's length;
 * size bytes of data follow it. */
size_t rfb_put_jpeg_header(uint8_t output[RFB_FRAME_HEADER_MAX], uint16_t width,
                           uint16_t height, size_t size);
size_t rfb_put_h264_header(uint8_t output[RFB_FRAME_HEADER_MAX], uint16_t width,
                           uint16_t height, size_t size, bool reset);
