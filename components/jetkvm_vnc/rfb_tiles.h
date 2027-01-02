/* 64x64 tiles for viewers that take neither H.264 nor JPEG. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rfb_codec.h"

#define RFB_TILE_SIZE 64U
#define RFB_TILE_PIXELS (RFB_TILE_SIZE * RFB_TILE_SIZE)
/* A rectangle header, the ZRLE framing and a tile of whole pixels. */
#define RFB_TILE_MAX_BYTES (RFB_RECTANGLE_BYTES + 16U + RFB_TILE_PIXELS * 4U)

/* O_UYY_E_VYY pixels at tile->x, tile->y; the position is a multiple of the
 * tile size. */
uint32_t rfb_tile_hash(const uint8_t *pixels, size_t stride, unsigned x, unsigned y,
                       unsigned width, unsigned height);
/* To 0x00RRGGBB, width pixels per line. */
void rfb_tile_rgb(const uint8_t *pixels, size_t stride, unsigned x, unsigned y,
                  unsigned width, unsigned height, uint32_t *rgb);

#define RFB_PALETTE_MAX 127U
#define RFB_PALETTE_SLOTS 256U

typedef struct {
    uint32_t colors[RFB_PALETTE_MAX];
    uint32_t slot_color[RFB_PALETTE_SLOTS];
    uint8_t slot_index[RFB_PALETTE_SLOTS];
    /* RFB_PALETTE_MAX + 1 when the tile has more colours. */
    unsigned count;
} rfb_palette_t;

/* Writes one rectangle of at most RFB_TILE_MAX_BYTES and returns its length.
 * ZRLE data is one zlib stream per connection: *zlib_started is false before
 * its first rectangle. The stream has stored blocks only, which cost no CPU
 * time and no history. */
size_t rfb_tile_encode(const uint32_t *rgb, unsigned x, unsigned y, unsigned width,
                       unsigned height, const rfb_pixel_format_t *format, bool zrle,
                       bool *zlib_started, rfb_palette_t *scratch, uint8_t *output);
