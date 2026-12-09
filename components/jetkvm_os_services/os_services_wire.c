/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "os_services_wire.h"


bool osvc_utf8_valid(const uint8_t *text, size_t length)
{
    size_t i = 0U;
    while (i < length) {
        const uint8_t lead = text[i];
        if (lead < 0x80U) {
            ++i;
            continue;
        }
        size_t extra;
        uint32_t code;
        uint32_t minimum;
        if ((lead & 0xe0U) == 0xc0U) {
            extra = 1U;
            code = lead & 0x1fU;
            minimum = 0x80U;
        } else if ((lead & 0xf0U) == 0xe0U) {
            extra = 2U;
            code = lead & 0x0fU;
            minimum = 0x800U;
        } else if ((lead & 0xf8U) == 0xf0U) {
            extra = 3U;
            code = lead & 0x07U;
            minimum = 0x10000U;
        } else {
            return false;
        }
        if (length - i <= extra) {
            return false;
        }
        for (size_t k = 1U; k <= extra; ++k) {
            const uint8_t next = text[i + k];
            if ((next & 0xc0U) != 0x80U) {
                return false;
            }
            code = (code << 6) | (next & 0x3fU);
        }
        if (code < minimum || code > 0x10ffffU ||
            (code >= 0xd800U && code <= 0xdfffU)) {
            return false;
        }
        i += extra + 1U;
    }
    return true;
}

bool osvc_file_name_valid(const uint8_t *name, size_t length)
{
    if (length == 0U || !osvc_utf8_valid(name, length)) {
        return false;
    }
    if ((length == 1U && name[0] == '.') ||
        (length == 2U && name[0] == '.' && name[1] == '.')) {
        return false;
    }
    for (size_t i = 0U; i < length; ++i) {
        const uint8_t byte = name[i];
        if (byte < 0x20U || byte == 0x7fU || byte == '/' || byte == '\\') {
            return false;
        }
        /* U+0080 to U+009F: in valid UTF-8, 0xc2 is only ever a lead byte. */
        if (byte == 0xc2U && name[i + 1U] <= 0x9fU) {
            return false;
        }
    }
    return true;
}

void osvc_snapshot_image_size(uint32_t width, uint32_t height,
                              uint32_t max_width, uint32_t max_height,
                              uint32_t *image_width, uint32_t *image_height)
{
    const uint32_t w = max_width != 0U && max_width < width ? max_width : width;
    const uint32_t h =
        max_height != 0U && max_height < height ? max_height : height;
    if (w * height <= h * width) {
        const uint32_t scaled = height * w / width;
        *image_width = w;
        *image_height = scaled != 0U ? scaled : 1U;
    } else {
        const uint32_t scaled = width * h / height;
        *image_width = scaled != 0U ? scaled : 1U;
        *image_height = h;
    }
}

bool osvc_jpeg_size(const uint8_t *jpeg, size_t length, uint32_t *width,
                    uint32_t *height)
{
    if (length < 2U || jpeg[0] != 0xffU || jpeg[1] != 0xd8U) {
        return false;
    }
    size_t at = 2U;
    for (;;) {
        if (at >= length || jpeg[at] != 0xffU) {
            return false;
        }
        /* Fill bytes may precede a marker. */
        while (at < length && jpeg[at] == 0xffU) {
            ++at;
        }
        if (at >= length) {
            return false;
        }
        const uint8_t marker = jpeg[at++];
        if (marker == 0xd9U || marker == 0xdaU || marker == 0x00U) {
            return false;
        }
        if (marker == 0x01U || (marker >= 0xd0U && marker <= 0xd7U)) {
            continue;
        }
        if (length - at < 2U) {
            return false;
        }
        const size_t segment = ((size_t)jpeg[at] << 8) | jpeg[at + 1U];
        if (segment < 2U || length - at < segment) {
            return false;
        }
        if (marker >= 0xc0U && marker <= 0xcfU && marker != 0xc4U &&
            marker != 0xc8U && marker != 0xccU) {
            if (segment < 7U) {
                return false;
            }
            *height = ((uint32_t)jpeg[at + 3U] << 8) | jpeg[at + 4U];
            *width = ((uint32_t)jpeg[at + 5U] << 8) | jpeg[at + 6U];
            return *width != 0U && *height != 0U;
        }
        at += segment;
    }
}

void osvc_format_fingerprint(const uint8_t digest[OSVC_FINGERPRINT_LEN],
                             char out[OSVC_FINGERPRINT_TEXT_CAPACITY])
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0U;
    for (size_t i = 0U; i < OSVC_FINGERPRINT_LEN; ++i) {
        if (i > 0U) {
            out[o++] = ':';
        }
        out[o++] = hex[digest[i] >> 4];
        out[o++] = hex[digest[i] & 0x0fU];
    }
    out[o] = '\0';
}

/*
 * Calls visit for the first byte of each NAL unit after a 3- or 4-byte start
 * code, until visit returns false. Returns false when the walk ended without
 * visit stopping it.
 */
typedef bool (*nal_visit_fn)(uint8_t header, void *state);

static bool walk_nal_units(const uint8_t *data, size_t length,
                           nal_visit_fn visit, void *state)
{
    size_t i = 0U;
    while (i + 3U < length) {
        if (data[i] == 0U && data[i + 1U] == 0U && data[i + 2U] == 1U) {
            i += 3U;
        } else if (data[i] == 0U && data[i + 1U] == 0U && data[i + 2U] == 0U &&
                   i + 4U < length && data[i + 3U] == 1U) {
            i += 4U;
        } else {
            ++i;
            continue;
        }
        if (i >= length) {
            return false;
        }
        if (!visit(data[i], state)) {
            return true;
        }
    }
    return false;
}

typedef struct {
    osvc_codec_t codec;
    bool keyframe;
} keyframe_state_t;

static bool visit_keyframe(uint8_t header, void *opaque)
{
    keyframe_state_t *state = opaque;
    if (state->codec == OSVC_CODEC_H265) {
        const uint8_t type = (uint8_t)((header >> 1) & 0x3fU);
        if (type <= 31U) {
            state->keyframe = type >= 19U && type <= 21U;
            return false;
        }
        return true;
    }
    const uint8_t type = header & 0x1fU;
    if (type >= 1U && type <= 5U) {
        state->keyframe = type == 5U;
        return false;
    }
    return true;
}

bool osvc_annexb_is_keyframe(osvc_codec_t codec, const uint8_t *data,
                             size_t length)
{
    keyframe_state_t state = { .codec = codec, .keyframe = false };
    (void)walk_nal_units(data, length, visit_keyframe, &state);
    return state.keyframe;
}

typedef struct {
    osvc_codec_t codec;
    bool vps;
    bool sps;
    bool pps;
} parameter_set_state_t;

static bool visit_parameter_sets(uint8_t header, void *opaque)
{
    parameter_set_state_t *state = opaque;
    if (state->codec == OSVC_CODEC_H265) {
        switch ((header >> 1) & 0x3fU) {
        case 32U:
            state->vps = true;
            break;
        case 33U:
            state->sps = true;
            break;
        case 34U:
            state->pps = true;
            break;
        default:
            break;
        }
        return !(state->vps && state->sps && state->pps);
    }
    switch (header & 0x1fU) {
    case 7U:
        state->sps = true;
        break;
    case 8U:
        state->pps = true;
        break;
    default:
        break;
    }
    return !(state->sps && state->pps);
}

bool osvc_annexb_has_parameter_sets(osvc_codec_t codec, const uint8_t *data,
                                    size_t length)
{
    parameter_set_state_t state = { .codec = codec };
    (void)walk_nal_units(data, length, visit_parameter_sets, &state);
    return codec == OSVC_CODEC_H265 ? state.vps && state.sps && state.pps :
                                      state.sps && state.pps;
}
