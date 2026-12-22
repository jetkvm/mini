#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Zero before the first call. */
typedef struct {
    uint16_t encode_width;
    uint16_t encode_height;
    uint32_t fingerprint;
    uint32_t matches;
    bool has_reference;
} jetkvm_video_screenshot_settle_t;
