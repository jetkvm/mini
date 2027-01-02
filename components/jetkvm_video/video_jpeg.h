/* The hardware JPEG encoder: one engine for the screenshots and for the
 * JPEG viewers of webrtc_viewer.h. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "driver/jpeg_encode.h"
#include "esp_err.h"

/* A captured line has no padding, and the encoder reads whole MCUs. */
#define VIDEO_JPEG_WIDTH_ALIGN 16U
/* The encoder reads whole MCUs: eight lines past a frame of 1080. */
#define VIDEO_JPEG_TAIL_BYTES(width_) ((size_t)(width_) * 3U / 2U * 8U)

/* More than the header that the driver writes with the CPU. */
#define VIDEO_JPEG_HEADER_BYTES 4096U

/* Created at the first call and kept. Its calls may come from any task: the
 * driver runs one at a time. */
esp_err_t video_jpeg_engine(jpeg_encoder_handle_t *engine);

/* Encodes a captured O_UYY_E_VYY frame in place, without a PPA pass.
 * registered_bytes is the size of the buffer's cache fast path registration:
 * the driver passes it to its cache sync, which is then skipped.
 * ESP_ERR_NOT_SUPPORTED for a width that is not whole MCUs, and
 * ESP_ERR_INVALID_STATE when the JPEG does not fit. */
esp_err_t video_jpeg_encode_capture(const uint8_t *pixels, size_t registered_bytes,
                                    uint16_t width, uint16_t height,
                                    uint8_t quality, uint8_t *output,
                                    size_t capacity, size_t *size);
