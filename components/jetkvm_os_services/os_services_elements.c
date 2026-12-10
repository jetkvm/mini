/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "os_services_elements.h"

#include <stdio.h>
#include <string.h>

/* Room that each line leaves for the left-out line and the terminator. */
#define TAIL_LEN (1U + sizeof(OSVC_ELEMENTS_LEFT_OUT))

typedef struct {
    osvc_elements_t *list;
    size_t at;
    size_t limit;
    bool overflow;
} line_t;

static void put(line_t *line, const char *text, size_t length)
{
    if (line->overflow || length > line->limit - line->at) {
        line->overflow = true;
        return;
    }
    memcpy(line->list->text + line->at, text, length);
    line->at += length;
}

static void put_text(line_t *line, const char *text)
{
    put(line, text, strlen(text));
}

static void put_pair(line_t *line, char separator, unsigned a, unsigned b)
{
    char number[24];
    const int n = snprintf(number, sizeof(number), " %u%c%u", a, separator, b);
    put(line, number, (size_t)n);
}

static void put_escape(line_t *line, char kind, int digits, uint32_t c)
{
    char escape[12];
    const int n =
        snprintf(escape, sizeof(escape), "\\%c%0*x", kind, digits, (unsigned)c);
    put(line, escape, (size_t)n);
}

/* The code points that a reader does not see as they are: the C1
 * controls, spaces other than U+0020, invisible format characters, line
 * and paragraph separators, private use and tags. */
static bool hidden(uint32_t c)
{
    return (c >= 0x80U && c <= 0xa0U) || c == 0xadU || c == 0x61cU ||
           c == 0x180eU || (c >= 0x2000U && c <= 0x200fU) ||
           (c >= 0x2028U && c <= 0x202fU) || (c >= 0x205fU && c <= 0x206fU) ||
           c == 0x3000U || (c >= 0xe000U && c <= 0xf8ffU) || c == 0xfeffU ||
           (c >= 0xfff9U && c <= 0xfffbU) || (c >= 0xe0000U && c <= 0xe007fU) ||
           c >= 0xf0000U;
}

/* text as a Go quoted string, with \u or \U for each hidden code point.
 * text is valid UTF-8. */
static void put_quoted(line_t *line, const char *text, size_t length)
{
    put(line, "\"", 1U);
    const uint8_t *p = (const uint8_t *)text;
    for (size_t i = 0U; i < length && !line->overflow;) {
        const uint8_t b = p[i];
        if (b < 0x80U) {
            static const char named[] = "\a\b\f\n\r\t\v";
            static const char letters[] = "abfnrtv";
            const char *found = b != 0U ? strchr(named, b) : NULL;
            if (b == '"' || b == '\\') {
                const char escape[2] = {'\\', (char)b};
                put(line, escape, 2U);
            } else if (found != NULL) {
                const char escape[2] = {'\\', letters[found - named]};
                put(line, escape, 2U);
            } else if (b < 0x20U || b == 0x7fU) {
                put_escape(line, 'x', 2, b);
            } else {
                put(line, (const char *)&p[i], 1U);
            }
            ++i;
            continue;
        }
        const size_t size = b >= 0xf0U ? 4U : b >= 0xe0U ? 3U : 2U;
        uint32_t c = b & (0x7fU >> size);
        for (size_t k = 1U; k < size; ++k) {
            c = (c << 6) | (p[i + k] & 0x3fU);
        }
        if (hidden(c)) {
            put_escape(line, c > 0xffffU ? 'U' : 'u', c > 0xffffU ? 8 : 4, c);
        } else {
            put(line, (const char *)&p[i], size);
        }
        i += size;
    }
    put(line, "\"", 1U);
}

/* A role as the sender names it, for example Button or push button. The
 * computer chooses it, so one that is not a plain name is quoted. */
static void put_role(line_t *line, const char *role, size_t length)
{
    for (size_t i = 0U; i < length; ++i) {
        const char c = role[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_')) {
            put_quoted(line, role, length);
            return;
        }
    }
    put(line, role, length);
}

void osvc_elements_begin(osvc_elements_t *list, char *buffer, size_t capacity)
{
    *list = (osvc_elements_t){
        .text = buffer,
        .capacity = capacity,
        .length = sizeof(OSVC_ELEMENTS_HEADING) - 1U,
    };
    memcpy(buffer, OSVC_ELEMENTS_HEADING, list->length);
}

void osvc_elements_add(osvc_elements_t *list,
                       const osvc_accessibility_record_t *record)
{
    if (list->full) {
        return;
    }
    line_t line = {
        .list = list,
        .at = list->length,
        .limit = list->capacity - TAIL_LEN,
    };
    put(&line, "\n", 1U);
    if (record->window) {
        put_text(&line, (record->flags & OSVC_ELEMENT_FOCUSED) != 0U ?
                            "window* " : "window ");
        put_quoted(&line, record->text[0], record->text_length[0]);
        put(&line, " ", 1U);
        put_quoted(&line, record->text[1], record->text_length[1]);
    } else {
        for (unsigned level = 1U; level < record->depth; ++level) {
            put(&line, "  ", 2U);
        }
        put_role(&line, record->text[0], record->text_length[0]);
        if (record->text_length[1] != 0U) {
            put(&line, " ", 1U);
            put_quoted(&line, record->text[1], record->text_length[1]);
        }
        if (record->text_length[2] != 0U) {
            put(&line, " = ", 3U);
            put_quoted(&line, record->text[2], record->text_length[2]);
        }
    }
    put_pair(&line, ',', record->x, record->y);
    put_pair(&line, 'x', record->width, record->height);
    static const struct {
        uint16_t flag;
        const char *name;
    } states[] = {
        {OSVC_ELEMENT_FOCUSED, " focused"},
        {OSVC_ELEMENT_DISABLED, " disabled"},
        {OSVC_ELEMENT_SELECTED, " selected"},
        {OSVC_ELEMENT_CHECKED, " checked"},
        {OSVC_ELEMENT_PASSWORD, " password"},
    };
    for (size_t i = 0U; !record->window && i < sizeof(states) / sizeof(states[0]);
         ++i) {
        if ((record->flags & states[i].flag) != 0U) {
            put_text(&line, states[i].name);
        }
    }
    if (line.overflow) {
        list->full = true;
        return;
    }
    list->length = line.at;
    list->lines++;
}

const char *osvc_elements_finish(osvc_elements_t *list, bool truncated)
{
    if (list->lines == 0U && !list->full) {
        return OSVC_ELEMENTS_NONE;
    }
    if (truncated || list->full) {
        list->text[list->length++] = '\n';
        memcpy(list->text + list->length, OSVC_ELEMENTS_LEFT_OUT,
               sizeof(OSVC_ELEMENTS_LEFT_OUT) - 1U);
        list->length += sizeof(OSVC_ELEMENTS_LEFT_OUT) - 1U;
    }
    list->text[list->length] = '\0';
    return list->text;
}

const char *osvc_elements_refusal(osvc_accessibility_status_t status)
{
    switch (status) {
    case OSVC_ACCESSIBILITY_UNSUPPORTED:
        return "No elements: OS Services cannot read them on this computer.";
    case OSVC_ACCESSIBILITY_BUSY:
        return "No elements: OS Services still reads them for an earlier call.";
    case OSVC_ACCESSIBILITY_DENIED:
        return "No elements: the computer does not let OS Services read other "
               "apps. On macOS, a person can give OS Services the "
               "Accessibility permission.";
    default:
        return "No elements: OS Services could not read them.";
    }
}
