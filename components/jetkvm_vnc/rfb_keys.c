#include "rfb_keys.h"

#include <string.h>

#include "rfb_keysyms.h"

#define USAGE_LEFT_CONTROL 0xe0U
#define USAGE_RIGHT_META 0xe7U
#define USAGE_SPACE 0x2cU
#define MODIFIER_LEFT_SHIFT 0x02U
#define MODIFIER_SHIFT 0x22U
#define MODIFIER_ALT_GR 0x40U
/* Control, Alt and Meta: the key keeps the modifiers that are held. */
#define MODIFIER_SHORTCUT 0x9dU
#define DEAD_KEYSYM_FIRST 0xfe50U

typedef struct {
    uint32_t keysym;
    uint8_t usage;
} keysym_usage_t;

static const keysym_usage_t s_keysym_usages[] = {
    {0x0020, 0x2c}, {0xfe03, 0xe6}, {0xfe20, 0x2b}, {0xff08, 0x2a}, {0xff09, 0x2b}, {0xff0d, 0x28},
    {0xff13, 0x48}, {0xff14, 0x47}, {0xff15, 0x46}, {0xff1b, 0x29}, {0xff50, 0x4a}, {0xff51, 0x50},
    {0xff52, 0x52}, {0xff53, 0x4f}, {0xff54, 0x51}, {0xff55, 0x4b}, {0xff56, 0x4e}, {0xff57, 0x4d},
    {0xff61, 0x46}, {0xff63, 0x49}, {0xff67, 0x65}, {0xff7e, 0xe6}, {0xff7f, 0x53}, {0xff8d, 0x58},
    {0xff95, 0x5f}, {0xff96, 0x5c}, {0xff97, 0x60}, {0xff98, 0x5e}, {0xff99, 0x5a}, {0xff9a, 0x61},
    {0xff9b, 0x5b}, {0xff9c, 0x59}, {0xff9d, 0x5d}, {0xff9e, 0x62}, {0xff9f, 0x63}, {0xffaa, 0x55},
    {0xffab, 0x57}, {0xffac, 0x85}, {0xffad, 0x56}, {0xffae, 0x63}, {0xffaf, 0x54}, {0xffb0, 0x62},
    {0xffb1, 0x59}, {0xffb2, 0x5a}, {0xffb3, 0x5b}, {0xffb4, 0x5c}, {0xffb5, 0x5d}, {0xffb6, 0x5e},
    {0xffb7, 0x5f}, {0xffb8, 0x60}, {0xffb9, 0x61}, {0xffbd, 0x67}, {0xffbe, 0x3a}, {0xffbf, 0x3b},
    {0xffc0, 0x3c}, {0xffc1, 0x3d}, {0xffc2, 0x3e}, {0xffc3, 0x3f}, {0xffc4, 0x40}, {0xffc5, 0x41},
    {0xffc6, 0x42}, {0xffc7, 0x43}, {0xffc8, 0x44}, {0xffc9, 0x45}, {0xffca, 0x68}, {0xffcb, 0x69},
    {0xffcc, 0x6a}, {0xffcd, 0x6b}, {0xffce, 0x6c}, {0xffcf, 0x6d}, {0xffd0, 0x6e}, {0xffd1, 0x6f},
    {0xffd2, 0x70}, {0xffd3, 0x71}, {0xffd4, 0x72}, {0xffd5, 0x73}, {0xffe1, 0xe1}, {0xffe2, 0xe5},
    {0xffe3, 0xe0}, {0xffe4, 0xe4}, {0xffe5, 0x39}, {0xffe7, 0xe3}, {0xffe8, 0xe7}, {0xffe9, 0xe2},
    {0xffea, 0xe6}, {0xffeb, 0xe3}, {0xffec, 0xe7}, {0xffff, 0x4c}, {0x1008ff11, 0x81}, {0x1008ff12, 0x7f},
    {0x1008ff13, 0x80},
};

/* XT set 1 scan codes; 0x80 marks the extended ones. */
static const uint8_t s_scancode_usages[256] = {
    [0x01] = 0x29, [0x02] = 0x1e, [0x03] = 0x1f, [0x04] = 0x20, [0x05] = 0x21, [0x06] = 0x22,
    [0x07] = 0x23, [0x08] = 0x24, [0x09] = 0x25, [0x0a] = 0x26, [0x0b] = 0x27, [0x0c] = 0x2d,
    [0x0d] = 0x2e, [0x0e] = 0x2a, [0x0f] = 0x2b, [0x10] = 0x14, [0x11] = 0x1a, [0x12] = 0x08,
    [0x13] = 0x15, [0x14] = 0x17, [0x15] = 0x1c, [0x16] = 0x18, [0x17] = 0x0c, [0x18] = 0x12,
    [0x19] = 0x13, [0x1a] = 0x2f, [0x1b] = 0x30, [0x1c] = 0x28, [0x1d] = 0xe0, [0x1e] = 0x04,
    [0x1f] = 0x16, [0x20] = 0x07, [0x21] = 0x09, [0x22] = 0x0a, [0x23] = 0x0b, [0x24] = 0x0d,
    [0x25] = 0x0e, [0x26] = 0x0f, [0x27] = 0x33, [0x28] = 0x34, [0x29] = 0x35, [0x2a] = 0xe1,
    [0x2b] = 0x31, [0x2c] = 0x1d, [0x2d] = 0x1b, [0x2e] = 0x06, [0x2f] = 0x19, [0x30] = 0x05,
    [0x31] = 0x11, [0x32] = 0x10, [0x33] = 0x36, [0x34] = 0x37, [0x35] = 0x38, [0x36] = 0xe5,
    [0x37] = 0x55, [0x38] = 0xe2, [0x39] = 0x2c, [0x3a] = 0x39, [0x3b] = 0x3a, [0x3c] = 0x3b,
    [0x3d] = 0x3c, [0x3e] = 0x3d, [0x3f] = 0x3e, [0x40] = 0x3f, [0x41] = 0x40, [0x42] = 0x41,
    [0x43] = 0x42, [0x44] = 0x43, [0x45] = 0x53, [0x46] = 0x47, [0x47] = 0x5f, [0x48] = 0x60,
    [0x49] = 0x61, [0x4a] = 0x56, [0x4b] = 0x5c, [0x4c] = 0x5d, [0x4d] = 0x5e, [0x4e] = 0x57,
    [0x4f] = 0x59, [0x50] = 0x5a, [0x51] = 0x5b, [0x52] = 0x62, [0x53] = 0x63, [0x54] = 0x46,
    [0x56] = 0x64, [0x57] = 0x44, [0x58] = 0x45, [0x59] = 0x67, [0x64] = 0x68, [0x65] = 0x69,
    [0x66] = 0x6a, [0x67] = 0x6b, [0x68] = 0x6c, [0x69] = 0x6d, [0x6a] = 0x6e, [0x6b] = 0x6f,
    [0x6c] = 0x70, [0x6d] = 0x71, [0x6e] = 0x72, [0x70] = 0x88, [0x73] = 0x87, [0x76] = 0x73,
    [0x79] = 0x8a, [0x7b] = 0x8b, [0x7d] = 0x89, [0x7e] = 0x85, [0x9c] = 0x58, [0x9d] = 0xe4,
    [0xa0] = 0x7f, [0xae] = 0x81, [0xb0] = 0x80, [0xb5] = 0x54, [0xb7] = 0x46, [0xb8] = 0xe6,
    [0xc5] = 0x53, [0xc6] = 0x48, [0xc7] = 0x4a, [0xc8] = 0x52, [0xc9] = 0x4b, [0xcb] = 0x50,
    [0xcd] = 0x4f, [0xcf] = 0x4d, [0xd0] = 0x51, [0xd1] = 0x4e, [0xd2] = 0x49, [0xd3] = 0x4c,
    [0xdb] = 0xe3, [0xdc] = 0xe7, [0xdd] = 0x65, [0xde] = 0x66,
};

static const uint16_t s_dead_characters[][2] = {
    {0x0060, 0}, {0x00b4, 0}, {0x005e, 0}, {0x007e, 0}, {0x00af, 0}, {0x02d8, 0}, {0x02d9, 0},
    {0x00a8, 0}, {0x02da, 0x00b0}, {0x02dd, 0}, {0x02c7, 0}, {0x00b8, 0}, {0x02db, 0},
};

static uint8_t keysym_usage(uint32_t keysym)
{
    size_t low = 0;
    size_t high = sizeof(s_keysym_usages) / sizeof(s_keysym_usages[0]);
    while (low < high) {
        const size_t middle = (low + high) / 2U;
        if (s_keysym_usages[middle].keysym < keysym) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    return low < sizeof(s_keysym_usages) / sizeof(s_keysym_usages[0]) &&
           s_keysym_usages[low].keysym == keysym ? s_keysym_usages[low].usage : 0U;
}

static uint32_t keysym_character(uint32_t keysym)
{
    if ((keysym >= 0x20U && keysym <= 0x7eU) || (keysym >= 0xa0U && keysym <= 0xffU)) {
        return keysym;
    }
    if ((keysym & 0xff000000U) == 0x01000000U) {
        return keysym & 0xffffffU;
    }
    const size_t count = sizeof(s_keysym_characters) / sizeof(s_keysym_characters[0]);
    size_t low = 0;
    size_t high = count;
    while (low < high) {
        const size_t middle = (low + high) / 2U;
        if (s_keysym_characters[middle][0] < keysym) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    return low < count && s_keysym_characters[low][0] == keysym ? s_keysym_characters[low][1] : 0U;
}

static bool has_case(uint32_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= 0xc0U && c <= 0xffU && c != 0xd7U && c != 0xdfU && c != 0xf7U) ||
           (c >= 0x100U && c <= 0x17eU && c != 0x138U && c != 0x149U) ||
           (c >= 0x386U && c <= 0x3ceU && c != 0x387U && c != 0x390U && c != 0x3b0U) ||
           (c >= 0x400U && c <= 0x52fU && !(c >= 0x482U && c <= 0x489U));
}

static size_t keysym_strokes(uint32_t keysym, const jetkvm_keyboard_layout_t *layout,
                             bool caps_lock,
                             jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX])
{
    const size_t dead_count = sizeof(s_dead_characters) / sizeof(s_dead_characters[0]);
    if (keysym >= DEAD_KEYSYM_FIRST && keysym < DEAD_KEYSYM_FIRST + dead_count) {
        const uint16_t *legends = s_dead_characters[keysym - DEAD_KEYSYM_FIRST];
        for (size_t i = 0; i < 2U && legends[i] != 0U; ++i) {
            if (jetkvm_keyboard_layout_strokes(layout, legends[i], strokes) == 2U &&
                strokes[1].key == USAGE_SPACE) {
                return 1;
            }
        }
        return 0;
    }
    const uint32_t character = keysym_character(keysym);
    const size_t count = character == 0U ? 0U :
        jetkvm_keyboard_layout_strokes(layout, character, strokes);
    if (count != 0U && caps_lock && has_case(character)) {
        strokes[count - 1U].modifier ^= MODIFIER_LEFT_SHIFT;
    }
    return count;
}

static rfb_key_report_t current_report(const rfb_keyboard_t *keyboard)
{
    rfb_key_report_t report = {0};
    size_t keys = 0;
    for (size_t i = 0; i < keyboard->held_count; ++i) {
        const rfb_held_key_t *held = &keyboard->held[i];
        if (held->usage >= USAGE_LEFT_CONTROL && held->usage <= USAGE_RIGHT_META) {
            report.modifier |= (uint8_t)(1U << (held->usage - USAGE_LEFT_CONTROL));
        } else {
            if (keys < RFB_REPORT_KEYS) {
                report.keys[keys] = held->usage;
            }
            ++keys;
        }
    }
    if (keyboard->held_count == 0U || keys > RFB_REPORT_KEYS) {
        return report;
    }
    const rfb_held_key_t *last = &keyboard->held[keyboard->held_count - 1U];
    if (last->typed && (report.modifier & MODIFIER_SHORTCUT) == 0U) {
        report.modifier = (uint8_t)((report.modifier & ~(MODIFIER_SHIFT | MODIFIER_ALT_GR)) |
                                    last->modifier);
    }
    return report;
}

static size_t add_change(rfb_keyboard_t *keyboard, rfb_key_report_t *reports, size_t count)
{
    const rfb_key_report_t report = current_report(keyboard);
    if (memcmp(&report, &keyboard->sent, sizeof(report)) == 0) {
        return count;
    }
    keyboard->sent = report;
    reports[count] = report;
    return count + 1U;
}

static void hold(rfb_keyboard_t *keyboard, rfb_held_key_t key)
{
    if (keyboard->held_count < RFB_HELD_KEYS_MAX) {
        keyboard->held[keyboard->held_count++] = key;
    }
}

static void drop(rfb_keyboard_t *keyboard, size_t index)
{
    memmove(&keyboard->held[index], &keyboard->held[index + 1U],
            (keyboard->held_count - index - 1U) * sizeof(keyboard->held[0]));
    --keyboard->held_count;
}

static bool has_room(const rfb_keyboard_t *keyboard, uint8_t usage)
{
    for (size_t i = 0; i < keyboard->held_count; ++i) {
        if (keyboard->held[i].usage == usage) {
            return true;
        }
    }
    return keyboard->held_count < RFB_HELD_KEYS_MAX;
}

static size_t set_key(rfb_keyboard_t *keyboard, bool down, rfb_held_key_t key,
                      rfb_key_report_t *reports)
{
    size_t index = 0;
    while (index < keyboard->held_count && keyboard->held[index].usage != key.usage) {
        ++index;
    }
    if (down && index == keyboard->held_count) {
        hold(keyboard, key);
    } else if (!down && index < keyboard->held_count) {
        drop(keyboard, index);
    }
    return add_change(keyboard, reports, 0);
}

static bool take_tapped(rfb_keyboard_t *keyboard, uint32_t keysym)
{
    for (size_t i = 0; i < RFB_TAPPED_KEYSYMS_MAX; ++i) {
        if (keyboard->tapped[i] == keysym) {
            keyboard->tapped[i] = 0;
            return true;
        }
    }
    return false;
}

/* A release can carry another keysym than the press, when Shift changed in
 * between. */
static size_t release_typed(rfb_keyboard_t *keyboard, uint32_t keysym, uint8_t usage,
                            rfb_key_report_t *reports)
{
    if (take_tapped(keyboard, keysym)) {
        return 0;
    }
    size_t same_keysym = keyboard->held_count;
    size_t same_usage = keyboard->held_count;
    size_t typed = keyboard->held_count;
    for (size_t i = 0; i < keyboard->held_count; ++i) {
        const rfb_held_key_t *held = &keyboard->held[i];
        if (held->typed && held->keysym == keysym) {
            same_keysym = i;
        }
        if (usage != 0U && held->usage == usage) {
            same_usage = i;
        }
        if (held->typed) {
            typed = i;
        }
    }
    const size_t index = same_keysym < keyboard->held_count ? same_keysym :
                         same_usage < keyboard->held_count ? same_usage : typed;
    if (index == keyboard->held_count) {
        return 0;
    }
    drop(keyboard, index);
    return add_change(keyboard, reports, 0);
}

size_t rfb_keyboard_keysym(rfb_keyboard_t *keyboard, bool down, uint32_t keysym,
                           const jetkvm_keyboard_layout_t *layout, bool caps_lock,
                           rfb_key_report_t reports[RFB_KEY_REPORTS_MAX])
{
    const uint8_t usage = keysym_usage(keysym);
    if (usage != 0U) {
        return set_key(keyboard, down, (rfb_held_key_t) {.usage = usage}, reports);
    }
    jetkvm_keyboard_stroke_t strokes[JETKVM_KEYBOARD_STROKES_MAX];
    const size_t count = keysym_strokes(keysym, layout, caps_lock, strokes);
    if (!down) {
        return release_typed(keyboard, keysym, count == 1U ? strokes[0].key : 0U, reports);
    }
    if (count == 1U && has_room(keyboard, strokes[0].key)) {
        return set_key(keyboard, true, (rfb_held_key_t) {
            .usage = strokes[0].key, .typed = true,
            .modifier = strokes[0].modifier, .keysym = keysym}, reports);
    }
    (void)take_tapped(keyboard, keysym);
    keyboard->tapped[keyboard->next_tapped] = keysym;
    keyboard->next_tapped = (uint8_t)((keyboard->next_tapped + 1U) % RFB_TAPPED_KEYSYMS_MAX);
    size_t sent = 0;
    const size_t held = keyboard->held_count;
    for (size_t i = 0; i < count; ++i) {
        hold(keyboard, (rfb_held_key_t) {.usage = strokes[i].key, .typed = true,
                                         .modifier = strokes[i].modifier});
        sent = add_change(keyboard, reports, sent);
        keyboard->held_count = held;
        sent = add_change(keyboard, reports, sent);
    }
    return sent;
}

bool rfb_keyboard_scancode(rfb_keyboard_t *keyboard, bool down, uint32_t scancode,
                           rfb_key_report_t reports[RFB_KEY_REPORTS_MAX], size_t *count)
{
    const uint8_t usage = scancode < sizeof(s_scancode_usages) ? s_scancode_usages[scancode] : 0U;
    *count = 0;
    if (usage == 0U) {
        return false;
    }
    *count = set_key(keyboard, down, (rfb_held_key_t) {.usage = usage}, reports);
    return true;
}
