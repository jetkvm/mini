/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_keyboard_layout.h"

#include <string.h>

#define NO_STROKE 0xffU

typedef struct {
    uint32_t codepoint;
    uint8_t keys[JETKVM_KEYBOARD_STROKES_MAX];
    uint8_t modifiers[JETKVM_KEYBOARD_STROKES_MAX];
} keyboard_char_t;

struct jetkvm_keyboard_layout {
    const char *id;
    const char *name;
    const char *json_head;
    const keyboard_char_t *chars;
    size_t char_count;
};
typedef struct jetkvm_keyboard_layout keyboard_layout_t;

typedef struct {
    uint32_t base;
    uint32_t mark;
    uint32_t composed;
} keyboard_composition_t;

typedef struct {
    uint32_t from;
    uint32_t to;
} keyboard_singleton_t;

#include "keyboard_layouts_table.h"

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

_Static_assert(COUNT(s_stroke_key_names) == COUNT(s_stroke_key_codes),
               "stroke key names and codes must pair up");
_Static_assert(COUNT(s_stroke_key_codes) < NO_STROKE,
               "a stroke key index must not be NO_STROKE");

size_t jetkvm_keyboard_layout_count(void)
{
    return COUNT(s_layouts);
}

const jetkvm_keyboard_layout_t *jetkvm_keyboard_layout_at(size_t index)
{
    return index < COUNT(s_layouts) ? &s_layouts[index] : NULL;
}

const jetkvm_keyboard_layout_t *jetkvm_keyboard_layout_find(const char *id)
{
    if (id == NULL) {
        return NULL;
    }
    for (size_t i = 0U; i < COUNT(s_layouts); ++i) {
        if (strcmp(s_layouts[i].id, id) == 0) {
            return &s_layouts[i];
        }
    }
    return NULL;
}

const jetkvm_keyboard_layout_t *jetkvm_keyboard_layout_find_or_en_us(
    const char *id)
{
    const jetkvm_keyboard_layout_t *layout = jetkvm_keyboard_layout_find(id);
    return layout ? layout : jetkvm_keyboard_layout_find("en-US");
}

const char *jetkvm_keyboard_layout_id(const jetkvm_keyboard_layout_t *layout)
{
    return layout ? layout->id : NULL;
}

const char *jetkvm_keyboard_layout_name(
    const jetkvm_keyboard_layout_t *layout)
{
    return layout ? layout->name : NULL;
}

static const keyboard_char_t *find_char(
    const jetkvm_keyboard_layout_t *layout, uint32_t codepoint)
{
    size_t low = 0U;
    size_t high = layout->char_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        uint32_t value = layout->chars[middle].codepoint;
        if (value == codepoint) {
            return &layout->chars[middle];
        }
        if (value < codepoint) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    return NULL;
}

size_t jetkvm_keyboard_layout_strokes(
    const jetkvm_keyboard_layout_t *layout, uint32_t character,
    jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX])
{
    const keyboard_char_t *entry =
        layout && strokes ? find_char(layout, character) : NULL;
    if (entry == NULL) {
        return 0U;
    }
    size_t count = 0U;
    while (count < JETKVM_KEYBOARD_STROKES_MAX &&
           entry->keys[count] != NO_STROKE) {
        strokes[count] = (jetkvm_keyboard_stroke_t){
            .key = s_stroke_key_codes[entry->keys[count]],
            .modifier = entry->modifiers[count],
        };
        count++;
    }
    return count;
}

static size_t utf8_decode(const uint8_t *text, size_t size,
                          uint32_t *codepoint)
{
    if (size == 0U) {
        return 0U;
    }
    uint8_t lead = text[0];
    if (lead < 0x80U) {
        *codepoint = lead;
        return 1U;
    }
    size_t length;
    uint32_t value;
    uint32_t minimum;
    if ((lead & 0xe0U) == 0xc0U) {
        length = 2U;
        value = lead & 0x1fU;
        minimum = 0x80U;
    } else if ((lead & 0xf0U) == 0xe0U) {
        length = 3U;
        value = lead & 0x0fU;
        minimum = 0x800U;
    } else if ((lead & 0xf8U) == 0xf0U) {
        length = 4U;
        value = lead & 0x07U;
        minimum = 0x10000U;
    } else {
        return 0U;
    }
    if (size < length) {
        return 0U;
    }
    for (size_t i = 1U; i < length; ++i) {
        if ((text[i] & 0xc0U) != 0x80U) {
            return 0U;
        }
        value = (value << 6) | (text[i] & 0x3fU);
    }
    if (value < minimum || value > 0x10ffffU ||
        (value >= 0xd800U && value <= 0xdfffU)) {
        return 0U;
    }
    *codepoint = value;
    return length;
}

bool jetkvm_utf8_valid(const uint8_t *text, size_t size)
{
    if (text == NULL) {
        return size == 0U;
    }
    size_t offset = 0U;
    while (offset < size) {
        uint32_t codepoint;
        size_t length = utf8_decode(text + offset, size - offset, &codepoint);
        if (length == 0U) {
            return false;
        }
        offset += length;
    }
    return true;
}

static uint32_t canonical(uint32_t codepoint)
{
    for (size_t i = 0U; i < COUNT(s_singletons); ++i) {
        if (s_singletons[i].from == codepoint) {
            return s_singletons[i].to;
        }
    }
    return codepoint;
}

static size_t first_composition(uint32_t base)
{
    size_t low = 0U;
    size_t high = COUNT(s_compositions);
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        if (s_compositions[middle].base < base) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    return low;
}

static uint32_t compose(uint32_t base, uint32_t mark)
{
    for (size_t i = first_composition(base);
         i < COUNT(s_compositions) && s_compositions[i].base == base; ++i) {
        if (s_compositions[i].mark == mark) {
            return s_compositions[i].composed;
        }
    }
    return 0U;
}

static bool composes(uint32_t base)
{
    size_t i = first_composition(base);
    return i < COUNT(s_compositions) && s_compositions[i].base == base;
}

size_t jetkvm_keyboard_text_next(const uint8_t *text, size_t size,
                                 bool complete, bool *after_cr,
                                 uint32_t *character)
{
    uint32_t codepoint;
    size_t used = text ? utf8_decode(text, size, &codepoint) : 0U;
    if (used == 0U) {
        return 0U;
    }
    if (codepoint == '\r' || codepoint == '\n') {
        *character = codepoint == '\n' && *after_cr ? 0U : '\n';
        *after_cr = codepoint == '\r';
        return used;
    }
    codepoint = canonical(codepoint);
    for (;;) {
        uint32_t mark;
        size_t length = utf8_decode(text + used, size - used, &mark);
        if (length == 0U) {
            if (!complete && composes(codepoint)) {
                return 0U;
            }
            break;
        }
        uint32_t composed = compose(codepoint, canonical(mark));
        if (composed == 0U) {
            break;
        }
        codepoint = composed;
        used += length;
    }
    *after_cr = false;
    *character = codepoint;
    return used;
}

typedef struct {
    char *output;
    size_t capacity;
    size_t length;
} json_writer_t;

static void put(json_writer_t *writer, const char *text, size_t size)
{
    if (writer->length + size < writer->capacity) {
        memcpy(writer->output + writer->length, text, size);
    } else {
        writer->capacity = 0U;
    }
    writer->length += size;
}

static void put_text(json_writer_t *writer, const char *text)
{
    put(writer, text, strlen(text));
}

static void put_escape(json_writer_t *writer, uint32_t codepoint)
{
    static const char hex[] = "0123456789abcdef";
    char escape[6] = {
        '\\', 'u',
        hex[(codepoint >> 12) & 0xfU], hex[(codepoint >> 8) & 0xfU],
        hex[(codepoint >> 4) & 0xfU], hex[codepoint & 0xfU],
    };
    put(writer, escape, sizeof(escape));
}

/* Go's encoding/json escapes HTML characters and U+2028/U+2029 too. */
static void put_json_character(json_writer_t *writer, uint32_t codepoint)
{
    put(writer, "\"", 1U);
    switch (codepoint) {
    case '"':
        put(writer, "\\\"", 2U);
        break;
    case '\\':
        put(writer, "\\\\", 2U);
        break;
    case '\b':
        put(writer, "\\b", 2U);
        break;
    case '\f':
        put(writer, "\\f", 2U);
        break;
    case '\n':
        put(writer, "\\n", 2U);
        break;
    case '\r':
        put(writer, "\\r", 2U);
        break;
    case '\t':
        put(writer, "\\t", 2U);
        break;
    case '<':
    case '>':
    case '&':
    case 0x2028U:
    case 0x2029U:
        put_escape(writer, codepoint);
        break;
    default:
        if (codepoint < 0x20U) {
            put_escape(writer, codepoint);
        } else if (codepoint < 0x80U) {
            char byte = (char)codepoint;
            put(writer, &byte, 1U);
        } else if (codepoint < 0x800U) {
            char bytes[2] = {
                (char)(0xc0U | (codepoint >> 6)),
                (char)(0x80U | (codepoint & 0x3fU)),
            };
            put(writer, bytes, sizeof(bytes));
        } else if (codepoint < 0x10000U) {
            char bytes[3] = {
                (char)(0xe0U | (codepoint >> 12)),
                (char)(0x80U | ((codepoint >> 6) & 0x3fU)),
                (char)(0x80U | (codepoint & 0x3fU)),
            };
            put(writer, bytes, sizeof(bytes));
        } else {
            char bytes[4] = {
                (char)(0xf0U | (codepoint >> 18)),
                (char)(0x80U | ((codepoint >> 12) & 0x3fU)),
                (char)(0x80U | ((codepoint >> 6) & 0x3fU)),
                (char)(0x80U | (codepoint & 0x3fU)),
            };
            put(writer, bytes, sizeof(bytes));
        }
        break;
    }
    put(writer, "\"", 1U);
}

static void put_stroke(json_writer_t *writer, uint8_t key, uint8_t modifier)
{
    put_text(writer, "{\"key\":\"");
    put_text(writer, s_stroke_key_names[key]);
    put(writer, "\"", 1U);
    if (modifier & 0x02U) {
        put_text(writer, modifier & 0x40U ?
                     ",\"modifiers\":[\"ShiftLeft\",\"AltRight\"]" :
                     ",\"modifiers\":[\"ShiftLeft\"]");
    } else if (modifier & 0x40U) {
        put_text(writer, ",\"modifiers\":[\"AltRight\"]");
    }
    put(writer, "}", 1U);
}

size_t jetkvm_keyboard_layout_json(const jetkvm_keyboard_layout_t *layout,
                                   char *output, size_t capacity)
{
    if (layout == NULL) {
        return 0U;
    }
    json_writer_t writer = {
        .output = output,
        .capacity = output ? capacity : 0U,
    };
    put_text(&writer, layout->json_head);
    put(&writer, "{", 1U);
    for (size_t i = 0U; i < layout->char_count; ++i) {
        const keyboard_char_t *entry = &layout->chars[i];
        if (i > 0U) {
            put(&writer, ",", 1U);
        }
        put_json_character(&writer, entry->codepoint);
        put(&writer, ":[", 2U);
        for (size_t j = 0U; j < JETKVM_KEYBOARD_STROKES_MAX &&
                            entry->keys[j] != NO_STROKE;
             ++j) {
            if (j > 0U) {
                put(&writer, ",", 1U);
            }
            put_stroke(&writer, entry->keys[j], entry->modifiers[j]);
        }
        put(&writer, "]", 1U);
    }
    put(&writer, "}}", 2U);
    if (writer.length < writer.capacity) {
        output[writer.length] = '\0';
    }
    return writer.length;
}
