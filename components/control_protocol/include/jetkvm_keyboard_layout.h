/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JETKVM_KEYBOARD_STROKES_MAX 2U

typedef struct {
    uint8_t key;
    uint8_t modifier;
} jetkvm_keyboard_stroke_t;

typedef struct jetkvm_keyboard_layout jetkvm_keyboard_layout_t;

typedef enum {
    JETKVM_KEYBOARD_SYSTEM_WINDOWS = 0,
    JETKVM_KEYBOARD_SYSTEM_LINUX,
    JETKVM_KEYBOARD_SYSTEM_MACOS,
} jetkvm_keyboard_system_t;

const char *jetkvm_keyboard_system_name(jetkvm_keyboard_system_t system);
bool jetkvm_keyboard_system_from_name(const char *name,
                                      jetkvm_keyboard_system_t *system);

size_t jetkvm_keyboard_layout_count(void);
const jetkvm_keyboard_layout_t *jetkvm_keyboard_layout_at(size_t index);
const jetkvm_keyboard_layout_t *jetkvm_keyboard_layout_find(const char *id);
const jetkvm_keyboard_layout_t *jetkvm_keyboard_layout_find_or_en_us(
    const char *id);
const char *jetkvm_keyboard_layout_id(const jetkvm_keyboard_layout_t *layout);
const char *jetkvm_keyboard_layout_name(
    const jetkvm_keyboard_layout_t *layout);
const jetkvm_keyboard_layout_t *jetkvm_keyboard_layout_on_system(
    const jetkvm_keyboard_layout_t *layout, jetkvm_keyboard_system_t system);

size_t jetkvm_keyboard_layout_strokes(
    const jetkvm_keyboard_layout_t *layout, uint32_t character,
    jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX]);

/* The key that types the character without a modifier. */
bool jetkvm_keyboard_layout_key(const jetkvm_keyboard_layout_t *layout,
                                uint32_t character, uint8_t *key);

/* The layout as JetKVM's getKeyboardLayoutData result. Returns its length;
 * it is written, with a NUL, only when it is shorter than capacity. */
size_t jetkvm_keyboard_layout_json(const jetkvm_keyboard_layout_t *layout,
                                   char *output, size_t capacity);

bool jetkvm_utf8_valid(const uint8_t *text, size_t size);

/*
 * Read the next character to type from valid UTF-8 text, as JetKVM
 * normalizes typed text: CR LF and CR become LF, and the canonical
 * compositions and singletons that give a character of some layout are
 * applied. *after_cr carries a CR from one call to the next. Returns the
 * bytes read; *character is 0 when they type nothing. Returns 0 at the end
 * of the text, and also before a character that a mark could still compose
 * with when the text is not complete.
 */
size_t jetkvm_keyboard_text_next(const uint8_t *text, size_t size,
                                 bool complete, bool *after_cr,
                                 uint32_t *character);

#ifdef __cplusplus
}
#endif
