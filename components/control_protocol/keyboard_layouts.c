/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_keyboard_layout.h"

#include <stdint.h>
#include <string.h>

#define STROKE_KEY 0x3fU
#define STROKE_SHIFT 0x40U
#define STROKE_ALTGR 0x80U
#define NO_STROKE STROKE_KEY
#define NO_CHAR SIZE_MAX
#define KEY_LAYERS 0x07U
#define KEY_DEAD_SHIFT 4U

typedef struct {
    uint16_t low;
    uint8_t strokes[JETKVM_KEYBOARD_STROKES_MAX];
} keyboard_char_t;

struct jetkvm_keyboard_layout {
    const char *id;
    const char *name;
    const char *template_name;
    const uint8_t *keys;
    size_t keys_size;
    const keyboard_char_t *chars;
    size_t char_count;
    size_t bmp_count;
};
typedef struct jetkvm_keyboard_layout keyboard_layout_t;

typedef struct {
    const keyboard_layout_t *layouts;
    size_t count;
} keyboard_system_layouts_t;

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

static const char *const s_system_names[] = {
    [JETKVM_KEYBOARD_SYSTEM_WINDOWS] = "windows",
    [JETKVM_KEYBOARD_SYSTEM_LINUX] = "linux",
    [JETKVM_KEYBOARD_SYSTEM_MACOS] = "macos",
};

_Static_assert(COUNT(s_system_layouts) == COUNT(s_system_names),
               "each target system needs its layout list");

const char *jetkvm_keyboard_system_name(jetkvm_keyboard_system_t system)
{
    return (size_t)system < COUNT(s_system_names) ? s_system_names[system] :
                                                    NULL;
}

bool jetkvm_keyboard_system_from_name(const char *name,
                                      jetkvm_keyboard_system_t *system)
{
    for (size_t i = 0U; name != NULL && i < COUNT(s_system_names); ++i) {
        if (strcmp(name, s_system_names[i]) == 0) {
            if (system != NULL) {
                *system = (jetkvm_keyboard_system_t)i;
            }
            return true;
        }
    }
    return false;
}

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

const jetkvm_keyboard_layout_t *jetkvm_keyboard_layout_on_system(
    const jetkvm_keyboard_layout_t *layout, jetkvm_keyboard_system_t system)
{
    if (layout == NULL || (size_t)system >= COUNT(s_system_layouts)) {
        return layout;
    }
    const keyboard_system_layouts_t *list = &s_system_layouts[system];
    for (size_t i = 0U; i < list->count; ++i) {
        if (strcmp(list->layouts[i].id, layout->id) == 0) {
            return &list->layouts[i];
        }
    }
    return layout;
}

static uint32_t char_codepoint(const jetkvm_keyboard_layout_t *layout,
                               size_t index)
{
    return layout->chars[index].low |
           (index >= layout->bmp_count ? 0x10000U : 0U);
}

static jetkvm_keyboard_stroke_t stroke_of(uint8_t stroke)
{
    return (jetkvm_keyboard_stroke_t){
        .key = s_stroke_key_codes[stroke & STROKE_KEY],
        .modifier = (uint8_t)(((stroke & STROKE_SHIFT) ? 0x02U : 0U) |
                              ((stroke & STROKE_ALTGR) ? 0x40U : 0U)),
    };
}

static size_t find_char(const jetkvm_keyboard_layout_t *layout,
                        uint32_t codepoint)
{
    size_t low = 0U;
    size_t high = layout->char_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        uint32_t value = char_codepoint(layout, middle);
        if (value == codepoint) {
            return middle;
        }
        if (value < codepoint) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    return NO_CHAR;
}

size_t jetkvm_keyboard_layout_strokes(
    const jetkvm_keyboard_layout_t *layout, uint32_t character,
    jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX])
{
    size_t index = layout && strokes ? find_char(layout, character) : NO_CHAR;
    if (index == NO_CHAR) {
        return 0U;
    }
    const keyboard_char_t *entry = &layout->chars[index];
    size_t count = 0U;
    while (count < JETKVM_KEYBOARD_STROKES_MAX &&
           entry->strokes[count] != NO_STROKE) {
        strokes[count] = stroke_of(entry->strokes[count]);
        count++;
    }
    return count;
}

bool jetkvm_keyboard_layout_key(const jetkvm_keyboard_layout_t *layout,
                                uint32_t character, uint8_t *key)
{
    jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX];
    if (jetkvm_keyboard_layout_strokes(layout, character, strokes) != 1U ||
        strokes[0].modifier != 0U) {
        return false;
    }
    *key = strokes[0].key;
    return true;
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
static void put_json_codepoint(json_writer_t *writer, uint32_t codepoint)
{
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
}

static void put_json_character(json_writer_t *writer, uint32_t codepoint)
{
    put(writer, "\"", 1U);
    put_json_codepoint(writer, codepoint);
    put(writer, "\"", 1U);
}

static void put_json_text(json_writer_t *writer, const char *text)
{
    const uint8_t *bytes = (const uint8_t *)text;
    size_t size = strlen(text);
    put(writer, "\"", 1U);
    for (size_t offset = 0U; offset < size;) {
        uint32_t codepoint;
        size_t length = utf8_decode(bytes + offset, size - offset, &codepoint);
        if (length == 0U) {
            break;
        }
        put_json_codepoint(writer, codepoint);
        offset += length;
    }
    put(writer, "\"", 1U);
}

typedef struct {
    const uint8_t *next;
    const uint8_t *end;
    uint8_t key;
    uint8_t layers;
    uint8_t dead;
    const uint8_t *legends;
} key_record_t;

static bool next_key_record(key_record_t *record)
{
    if (record->next + 2 > record->end) {
        return false;
    }
    record->key = record->next[0];
    record->layers = record->next[1] & KEY_LAYERS;
    record->dead = (uint8_t)(record->next[1] >> KEY_DEAD_SHIFT);
    record->legends = record->next + 2;
    const uint8_t *cursor = record->legends;
    for (uint8_t i = 0U; i < record->layers && cursor < record->end; ++i) {
        uint32_t codepoint = 0U;
        size_t length = *cursor == 0U ? 1U :
            utf8_decode(cursor, (size_t)(record->end - cursor), &codepoint);
        if (length == 0U) {
            return false;
        }
        cursor += length;
    }
    record->next = cursor;
    return true;
}

static void put_key_legends(json_writer_t *writer,
                            const key_record_t *record)
{
    const uint8_t *cursor = record->legends;
    put(writer, "[", 1U);
    for (uint8_t i = 0U; i < record->layers; ++i) {
        if (i > 0U) {
            put(writer, ",", 1U);
        }
        if (*cursor == 0U) {
            put(writer, "\"\"", 2U);
            cursor++;
            continue;
        }
        uint32_t codepoint = 0U;
        cursor += utf8_decode(cursor, (size_t)(record->next - cursor),
                              &codepoint);
        put_json_character(writer, codepoint);
    }
    put(writer, "]", 1U);
}

static void put_keys(json_writer_t *writer,
                     const jetkvm_keyboard_layout_t *layout)
{
    key_record_t record = {
        .next = layout->keys,
        .end = layout->keys + layout->keys_size,
    };
    bool any_dead = false;
    put_text(writer, ",\"keys\":{");
    for (bool first = true; next_key_record(&record); first = false) {
        if (!first) {
            put(writer, ",", 1U);
        }
        put_json_text(writer, s_stroke_key_names[record.key]);
        put(writer, ":", 1U);
        put_key_legends(writer, &record);
        any_dead = any_dead || record.dead != 0U;
    }
    put(writer, "}", 1U);
    if (!any_dead) {
        return;
    }
    record.next = layout->keys;
    put_text(writer, ",\"dead\":{");
    for (bool first = true; next_key_record(&record);) {
        if (record.dead == 0U) {
            continue;
        }
        if (!first) {
            put(writer, ",", 1U);
        }
        first = false;
        put_json_text(writer, s_stroke_key_names[record.key]);
        put(writer, ":[", 2U);
        for (unsigned layer = 0U, listed = 0U; layer < 4U; ++layer) {
            if ((record.dead & (1U << layer)) == 0U) {
                continue;
            }
            char digit = (char)('0' + layer);
            if (listed++ > 0U) {
                put(writer, ",", 1U);
            }
            put(writer, &digit, 1U);
        }
        put(writer, "]", 1U);
    }
    put(writer, "}", 1U);
}

static void put_stroke(json_writer_t *writer, uint8_t stroke)
{
    put_text(writer, "{\"key\":\"");
    put_text(writer, s_stroke_key_names[stroke & STROKE_KEY]);
    put(writer, "\"", 1U);
    if (stroke & STROKE_SHIFT) {
        put_text(writer, stroke & STROKE_ALTGR ?
                     ",\"modifiers\":[\"ShiftLeft\",\"AltRight\"]" :
                     ",\"modifiers\":[\"ShiftLeft\"]");
    } else if (stroke & STROKE_ALTGR) {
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
    put_text(&writer, "{\"id\":");
    put_json_text(&writer, layout->id);
    put_text(&writer, ",\"name\":");
    put_json_text(&writer, layout->name);
    put_text(&writer, ",\"template\":");
    put_json_text(&writer, layout->template_name);
    put_keys(&writer, layout);
    put_text(&writer, ",\"chars\":{");
    for (size_t i = 0U; i < layout->char_count; ++i) {
        const keyboard_char_t *entry = &layout->chars[i];
        if (i > 0U) {
            put(&writer, ",", 1U);
        }
        put_json_character(&writer, char_codepoint(layout, i));
        put(&writer, ":[", 2U);
        for (size_t j = 0U; j < JETKVM_KEYBOARD_STROKES_MAX &&
                            entry->strokes[j] != NO_STROKE;
             ++j) {
            if (j > 0U) {
                put(&writer, ",", 1U);
            }
            put_stroke(&writer, entry->strokes[j]);
        }
        put(&writer, "]", 1U);
    }
    put(&writer, "}}", 2U);
    if (writer.length < writer.capacity) {
        output[writer.length] = '\0';
    }
    return writer.length;
}
