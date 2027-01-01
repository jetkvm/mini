/* X11 keysyms and QEMU scan codes to USB keyboard reports. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jetkvm_keyboard_layout.h"

#define RFB_REPORT_KEYS 6U
#define RFB_HELD_KEYS_MAX 16U
#define RFB_TAPPED_KEYSYMS_MAX 16U
/* A press and a release of each stroke. */
#define RFB_KEY_REPORTS_MAX (2U * JETKVM_KEYBOARD_STROKES_MAX)

typedef struct {
    uint8_t modifier;
    uint8_t keys[RFB_REPORT_KEYS];
} rfb_key_report_t;

typedef struct {
    uint8_t usage;
    /* From a character: the layout's modifier replaces the held Shift. */
    bool typed;
    uint8_t modifier;
    uint32_t keysym;
} rfb_held_key_t;

typedef struct {
    rfb_held_key_t held[RFB_HELD_KEYS_MAX];
    size_t held_count;
    rfb_key_report_t sent;
    /* Pressed and released at once, so that their release is ignored. */
    uint32_t tapped[RFB_TAPPED_KEYSYMS_MAX];
    uint8_t next_tapped;
} rfb_keyboard_t;

/* Both write the reports to send, in order. */
size_t rfb_keyboard_keysym(rfb_keyboard_t *keyboard, bool down, uint32_t keysym,
                           const jetkvm_keyboard_layout_t *layout, bool caps_lock,
                           rfb_key_report_t reports[RFB_KEY_REPORTS_MAX]);
/* False for a scan code without a key; use the keysym then. */
bool rfb_keyboard_scancode(rfb_keyboard_t *keyboard, bool down, uint32_t scancode,
                           rfb_key_report_t reports[RFB_KEY_REPORTS_MAX], size_t *count);
