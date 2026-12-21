/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_api_actions.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static bool fail_reason(char *reason, size_t capacity, const char *format, ...)
{
    if (reason != NULL && capacity > 0U) {
        va_list arguments;
        va_start(arguments, format);
        vsnprintf(reason, capacity, format, arguments);
        va_end(arguments);
    }
    return false;
}

const char *jetkvm_api_action_type_name(jetkvm_api_action_type_t type)
{
    switch (type) {
    case JETKVM_API_ACTION_TYPE_TEXT:
        return "type_text";
    case JETKVM_API_ACTION_PRESS_KEY:
        return "press_key";
    case JETKVM_API_ACTION_KEY_DOWN:
        return "key_down";
    case JETKVM_API_ACTION_KEY_UP:
        return "key_up";
    case JETKVM_API_ACTION_CLICK:
        return "click";
    case JETKVM_API_ACTION_MOVE_MOUSE:
        return "move_mouse";
    case JETKVM_API_ACTION_SCROLL:
        return "scroll";
    case JETKVM_API_ACTION_WAIT_MS:
        return "wait_ms";
    case JETKVM_API_ACTION_WAIT_FOR_SCREEN:
        return "wait_for_screen";
    case JETKVM_API_ACTION_SCREENSHOT:
        return "screenshot";
    }
    return "unknown";
}

static bool map_full_point(const jetkvm_api_screen_t *screen, int span_width,
                           int span_height, int x, int y,
                           jetkvm_api_point_t *point)
{
    if (screen->source_width <= 0 || screen->source_height <= 0 ||
        span_width <= 0 || span_height <= 0 || x < 0 || y < 0 ||
        x >= span_width || y >= span_height) {
        return false;
    }
    const int64_t num_x = 2 * (int64_t)x + 1;
    const int64_t num_y = 2 * (int64_t)y + 1;
    const int64_t den_x = 2 * (int64_t)span_width;
    const int64_t den_y = 2 * (int64_t)span_height;
    point->hid_x = (int)(num_x * JETKVM_API_ABS_MOUSE_MAX / den_x);
    point->hid_y = (int)(num_y * JETKVM_API_ABS_MOUSE_MAX / den_y);
    point->screen_x = (int)(num_x * screen->source_width / den_x);
    point->screen_y = (int)(num_y * screen->source_height / den_y);
    point->pointer_x_ppm = (int)(num_x * 1000000 / den_x);
    point->pointer_y_ppm = (int)(num_y * 1000000 / den_y);
    return true;
}

bool jetkvm_api_action_point(const jetkvm_api_screen_t *screen,
                             jetkvm_api_coord_space_t space,
                             int image_width, int image_height,
                             int x, int y, jetkvm_api_point_t *point)
{
    if (screen == NULL || point == NULL) {
        return false;
    }
    if (image_width < 0 || image_height < 0 ||
        (image_width > 0) != (image_height > 0)) {
        return false;
    }
    if (image_width > 0 && image_height > 0) {
        return map_full_point(screen, image_width, image_height, x, y, point);
    }
    if (space == JETKVM_API_COORD_FULL) {
        return map_full_point(screen, screen->source_width,
                              screen->source_height, x, y, point);
    }
    return jetkvm_api_screen_point(screen, x, y, point);
}

bool jetkvm_api_key_hold_down(jetkvm_api_key_hold_t *hold, uint8_t modifier,
                              const uint8_t keys[6])
{
    uint8_t next[6];
    memcpy(next, hold->keys, sizeof(next));
    for (size_t i = 0U; i < 6U; ++i) {
        const uint8_t code = keys[i];
        if (code == 0U) {
            continue;
        }
        bool present = false;
        size_t free_slot = 6U;
        for (size_t j = 0U; j < 6U; ++j) {
            if (next[j] == code) {
                present = true;
                break;
            }
            if (next[j] == 0U && free_slot == 6U) {
                free_slot = j;
            }
        }
        if (present) {
            continue;
        }
        if (free_slot == 6U) {
            return false;
        }
        next[free_slot] = code;
    }
    hold->modifier |= modifier;
    memcpy(hold->keys, next, sizeof(hold->keys));
    hold->dirty = true;
    return true;
}

void jetkvm_api_key_hold_up(jetkvm_api_key_hold_t *hold, uint8_t modifier,
                            const uint8_t keys[6])
{
    hold->modifier = (uint8_t)(hold->modifier & (uint8_t)~modifier);
    uint8_t compacted[6] = { 0 };
    size_t out = 0U;
    for (size_t i = 0U; i < 6U; ++i) {
        const uint8_t code = hold->keys[i];
        if (code == 0U) {
            continue;
        }
        bool remove = false;
        for (size_t j = 0U; j < 6U; ++j) {
            if (keys[j] != 0U && keys[j] == code) {
                remove = true;
                break;
            }
        }
        if (!remove) {
            compacted[out++] = code;
        }
    }
    memcpy(hold->keys, compacted, sizeof(hold->keys));
    hold->dirty = true;
}

void jetkvm_api_key_hold_clear(jetkvm_api_key_hold_t *hold)
{
    hold->modifier = 0U;
    memset(hold->keys, 0, sizeof(hold->keys));
}

bool jetkvm_api_key_hold_active(const jetkvm_api_key_hold_t *hold)
{
    return hold->modifier != 0U || hold->keys[0] != 0U;
}

static bool utf8_count_valid(const char *text, size_t size, size_t *characters)
{
    size_t count = 0U;
    size_t i = 0U;
    while (i < size) {
        const uint8_t c0 = (uint8_t)text[i];
        if (c0 < 0x80U) {
            i += 1U;
        } else if (c0 >= 0xC2U && c0 <= 0xDFU) {
            if (i + 1U >= size || ((uint8_t)text[i + 1U] & 0xC0U) != 0x80U) {
                return false;
            }
            i += 2U;
        } else if (c0 >= 0xE0U && c0 <= 0xEFU) {
            if (i + 2U >= size) {
                return false;
            }
            const uint8_t c1 = (uint8_t)text[i + 1U];
            const uint8_t c2 = (uint8_t)text[i + 2U];
            if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U) {
                return false;
            }
            if ((c0 == 0xE0U && c1 < 0xA0U) || (c0 == 0xEDU && c1 >= 0xA0U)) {
                return false;
            }
            i += 3U;
        } else if (c0 >= 0xF0U && c0 <= 0xF4U) {
            if (i + 3U >= size) {
                return false;
            }
            const uint8_t c1 = (uint8_t)text[i + 1U];
            const uint8_t c2 = (uint8_t)text[i + 2U];
            const uint8_t c3 = (uint8_t)text[i + 3U];
            if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U ||
                (c3 & 0xC0U) != 0x80U) {
                return false;
            }
            if ((c0 == 0xF0U && c1 < 0x90U) || (c0 == 0xF4U && c1 >= 0x90U)) {
                return false;
            }
            i += 4U;
        } else {
            return false;
        }
        count++;
    }
    *characters = count;
    return true;
}

static bool json_int_in_range(const cJSON *item, int64_t min_value,
                              int64_t max_value, int64_t *out)
{
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    const double d = item->valuedouble;
    if (!(d >= (double)min_value && d <= (double)max_value)) {
        return false;
    }
    const int64_t integer = (int64_t)d;
    if ((double)integer != d) {
        return false;
    }
    *out = integer;
    return true;
}

static bool parse_required_int(const cJSON *object, const char *name,
                               int64_t min_value, int64_t max_value,
                               int *out, size_t step_index,
                               char *reason, size_t capacity)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    int64_t value = 0;
    if (!json_int_in_range(item, min_value, max_value, &value)) {
        return fail_reason(reason, capacity,
                           "step %u: %s must be an integer from %lld to %lld",
                           (unsigned)step_index, name, (long long)min_value,
                           (long long)max_value);
    }
    *out = (int)value;
    return true;
}

static bool parse_optional_int(const cJSON *object, const char *name,
                               int64_t min_value, int64_t max_value,
                               int fallback, int *out, size_t step_index,
                               char *reason, size_t capacity)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (item == NULL) {
        *out = fallback;
        return true;
    }
    int64_t value = 0;
    if (!json_int_in_range(item, min_value, max_value, &value)) {
        return fail_reason(reason, capacity,
                           "step %u: %s must be an integer from %lld to %lld",
                           (unsigned)step_index, name, (long long)min_value,
                           (long long)max_value);
    }
    *out = (int)value;
    return true;
}

static bool parse_shot_opts(const cJSON *object, size_t step_index,
                            bool *has_region, jetkvm_api_region_t *region,
                            bool *full_size, uint8_t *quality,
                            char *reason, size_t capacity)
{
    *has_region = false;
    *full_size = false;
    *quality = 0U;
    const cJSON *region_item =
        cJSON_GetObjectItemCaseSensitive(object, "region");
    if (region_item != NULL) {
        if (!cJSON_IsString(region_item) ||
            !jetkvm_api_region_parse(region_item->valuestring, region)) {
            return fail_reason(reason, capacity,
                               "step %u: region must be x,y,width,height",
                               (unsigned)step_index);
        }
        *has_region = true;
    }
    const cJSON *size_item = cJSON_GetObjectItemCaseSensitive(object, "size");
    if (size_item != NULL) {
        if (!cJSON_IsString(size_item) ||
            strcmp(size_item->valuestring, "full") != 0) {
            return fail_reason(reason, capacity,
                               "step %u: size must be full, or left out",
                               (unsigned)step_index);
        }
        *full_size = true;
    }
    const cJSON *quality_item =
        cJSON_GetObjectItemCaseSensitive(object, "quality");
    if (quality_item != NULL) {
        int64_t value = 0;
        if (!json_int_in_range(quality_item, 1, 100, &value)) {
            return fail_reason(
                reason, capacity,
                "step %u: quality must be an integer from 1 to 100",
                (unsigned)step_index);
        }
        *quality = (uint8_t)value;
    }
    return true;
}

static bool parse_step(const cJSON *object, size_t index,
                       jetkvm_api_key_usage_fn key_usage,
                       jetkvm_api_text_validate_fn text_validate,
                       void *text_ctx, jetkvm_api_action_batch_t *batch,
                       jetkvm_api_action_step_t *step,
                       char *reason, size_t capacity)
{
    if (!cJSON_IsObject(object)) {
        return fail_reason(reason, capacity, "step %u: must be an object",
                           (unsigned)index);
    }
    const cJSON *type_item = cJSON_GetObjectItemCaseSensitive(object, "type");
    if (!cJSON_IsString(type_item) || type_item->valuestring[0] == '\0') {
        return fail_reason(reason, capacity, "step %u: type must be a string",
                           (unsigned)index);
    }
    const char *type = type_item->valuestring;
    memset(step, 0, sizeof(*step));

    if (strcmp(type, "type_text") == 0) {
        const cJSON *text_item =
            cJSON_GetObjectItemCaseSensitive(object, "text");
        if (!cJSON_IsString(text_item) || text_item->valuestring[0] == '\0') {
            return fail_reason(reason, capacity,
                               "step %u: text must not be empty",
                               (unsigned)index);
        }
        const char *text = text_item->valuestring;
        const size_t size = strlen(text);
        size_t characters = 0U;
        if (!utf8_count_valid(text, size, &characters)) {
            return fail_reason(reason, capacity,
                               "step %u: text must be valid UTF-8",
                               (unsigned)index);
        }
        if (characters > JETKVM_API_ACTION_MAX_TYPE_TEXT) {
            return fail_reason(reason, capacity,
                               "step %u: text must have at most %u characters",
                               (unsigned)index,
                               (unsigned)JETKVM_API_ACTION_MAX_TYPE_TEXT);
        }
        if (text_validate != NULL) {
            char err[160] = { 0 };
            if (!text_validate(text, size, text_ctx, err, sizeof(err))) {
                return fail_reason(reason, capacity, "step %u: %s",
                                   (unsigned)index,
                                   err[0] != '\0' ? err : "text cannot be typed");
            }
        }
        step->type = JETKVM_API_ACTION_TYPE_TEXT;
        step->data.type_text.text = text;
        step->data.type_text.size = size;
        step->data.type_text.characters = characters;
        return true;
    }

    if (strcmp(type, "press_key") == 0) {
        const cJSON *keys_item =
            cJSON_GetObjectItemCaseSensitive(object, "keys");
        if (!cJSON_IsString(keys_item) || keys_item->valuestring[0] == '\0') {
            return fail_reason(reason, capacity,
                               "step %u: keys must not be empty",
                               (unsigned)index);
        }
        char err[160] = { 0 };
        if (!jetkvm_api_key_combination(keys_item->valuestring, key_usage,
                                        &step->data.press_key.modifier,
                                        step->data.press_key.keys,
                                        err, sizeof(err))) {
            return fail_reason(reason, capacity, "step %u: %s",
                               (unsigned)index, err);
        }
        int repeat = 1;
        if (!parse_optional_int(object, "repeat", 1,
                                JETKVM_API_ACTION_MAX_REPEAT, 1, &repeat,
                                index, reason, capacity)) {
            return false;
        }
        step->type = JETKVM_API_ACTION_PRESS_KEY;
        step->data.press_key.keys_text = keys_item->valuestring;
        step->data.press_key.repeat = repeat;
        return true;
    }

    if (strcmp(type, "key_down") == 0) {
        const cJSON *key_item = cJSON_GetObjectItemCaseSensitive(object, "key");
        if (key_item == NULL) {
            key_item = cJSON_GetObjectItemCaseSensitive(object, "keys");
        }
        if (!cJSON_IsString(key_item) || key_item->valuestring[0] == '\0') {
            return fail_reason(reason, capacity,
                               "step %u: key must not be empty",
                               (unsigned)index);
        }
        char err[160] = { 0 };
        if (!jetkvm_api_key_combination(key_item->valuestring, key_usage,
                                        &step->data.key_down.modifier,
                                        step->data.key_down.keys,
                                        err, sizeof(err))) {
            return fail_reason(reason, capacity, "step %u: %s",
                               (unsigned)index, err);
        }
        step->type = JETKVM_API_ACTION_KEY_DOWN;
        step->data.key_down.keys_text = key_item->valuestring;
        return true;
    }

    if (strcmp(type, "key_up") == 0) {
        const cJSON *key_item = cJSON_GetObjectItemCaseSensitive(object, "key");
        if (key_item == NULL) {
            key_item = cJSON_GetObjectItemCaseSensitive(object, "keys");
        }
        step->type = JETKVM_API_ACTION_KEY_UP;
        if (key_item == NULL) {
            step->data.key_up.release_all = true;
            return true;
        }
        if (!cJSON_IsString(key_item) || key_item->valuestring[0] == '\0') {
            return fail_reason(reason, capacity,
                               "step %u: key must be a key name or all",
                               (unsigned)index);
        }
        if (strcmp(key_item->valuestring, "all") == 0) {
            step->data.key_up.release_all = true;
            return true;
        }
        char err[160] = { 0 };
        if (!jetkvm_api_key_combination(key_item->valuestring, key_usage,
                                        &step->data.key_up.modifier,
                                        step->data.key_up.keys,
                                        err, sizeof(err))) {
            return fail_reason(reason, capacity, "step %u: %s",
                               (unsigned)index, err);
        }
        step->data.key_up.keys_text = key_item->valuestring;
        return true;
    }

    if (strcmp(type, "click") == 0) {
        int x = 0;
        int y = 0;
        int count = 1;
        if (!parse_required_int(object, "x", 0, JETKVM_API_ACTION_MAX_IMAGE_DIM,
                                &x, index, reason, capacity) ||
            !parse_required_int(object, "y", 0, JETKVM_API_ACTION_MAX_IMAGE_DIM,
                                &y, index, reason, capacity) ||
            !parse_optional_int(object, "count", 1, 3, 1, &count, index,
                                reason, capacity)) {
            return false;
        }
        uint8_t mask = 1U;
        const char *button_name = "left";
        const cJSON *button_item =
            cJSON_GetObjectItemCaseSensitive(object, "button");
        if (button_item != NULL) {
            if (!cJSON_IsString(button_item)) {
                return fail_reason(reason, capacity,
                                   "step %u: button must be left, right or "
                                   "middle",
                                   (unsigned)index);
            }
            if (strcmp(button_item->valuestring, "left") == 0) {
                mask = 1U;
                button_name = "left";
            } else if (strcmp(button_item->valuestring, "right") == 0) {
                mask = 2U;
                button_name = "right";
            } else if (strcmp(button_item->valuestring, "middle") == 0) {
                mask = 4U;
                button_name = "middle";
            } else {
                return fail_reason(reason, capacity,
                                   "step %u: button must be left, right or "
                                   "middle",
                                   (unsigned)index);
            }
        }
        step->type = JETKVM_API_ACTION_CLICK;
        step->data.click.x = x;
        step->data.click.y = y;
        step->data.click.button_mask = mask;
        step->data.click.count = count;
        step->data.click.button_name = button_name;
        batch->needs_pointer = true;
        batch->needs_screen = true;
        return true;
    }

    if (strcmp(type, "move_mouse") == 0) {
        int x = 0;
        int y = 0;
        if (!parse_required_int(object, "x", 0, JETKVM_API_ACTION_MAX_IMAGE_DIM,
                                &x, index, reason, capacity) ||
            !parse_required_int(object, "y", 0, JETKVM_API_ACTION_MAX_IMAGE_DIM,
                                &y, index, reason, capacity)) {
            return false;
        }
        step->type = JETKVM_API_ACTION_MOVE_MOUSE;
        step->data.move_mouse.x = x;
        step->data.move_mouse.y = y;
        batch->needs_pointer = true;
        batch->needs_screen = true;
        return true;
    }

    if (strcmp(type, "scroll") == 0) {
        int x = 0;
        int y = 0;
        int amount = 3;
        if (!parse_required_int(object, "x", 0, JETKVM_API_ACTION_MAX_IMAGE_DIM,
                                &x, index, reason, capacity) ||
            !parse_required_int(object, "y", 0, JETKVM_API_ACTION_MAX_IMAGE_DIM,
                                &y, index, reason, capacity) ||
            !parse_optional_int(object, "amount", 1,
                                JETKVM_API_ACTION_MAX_SCROLL, 3, &amount,
                                index, reason, capacity)) {
            return false;
        }
        const cJSON *dir_item =
            cJSON_GetObjectItemCaseSensitive(object, "direction");
        if (!cJSON_IsString(dir_item)) {
            return fail_reason(reason, capacity,
                               "step %u: direction must be up, down, left or "
                               "right",
                               (unsigned)index);
        }
        int8_t wx = 0;
        int8_t wy = 0;
        const char *dir = dir_item->valuestring;
        if (strcmp(dir, "down") == 0) {
            wy = -1;
        } else if (strcmp(dir, "up") == 0) {
            wy = 1;
        } else if (strcmp(dir, "right") == 0) {
            wx = 1;
        } else if (strcmp(dir, "left") == 0) {
            wx = -1;
        } else {
            return fail_reason(reason, capacity,
                               "step %u: direction must be up, down, left or "
                               "right",
                               (unsigned)index);
        }
        step->type = JETKVM_API_ACTION_SCROLL;
        step->data.scroll.x = x;
        step->data.scroll.y = y;
        step->data.scroll.wheel_x = wx;
        step->data.scroll.wheel_y = wy;
        step->data.scroll.amount = amount;
        step->data.scroll.direction_name = dir;
        batch->needs_pointer = true;
        batch->needs_screen = true;
        return true;
    }

    if (strcmp(type, "wait_ms") == 0) {
        int ms = 0;
        if (!parse_required_int(object, "ms", 0,
                                JETKVM_API_ACTION_MAX_WAIT_MS, &ms, index,
                                reason, capacity)) {
            return false;
        }
        step->type = JETKVM_API_ACTION_WAIT_MS;
        step->data.wait_ms.ms = (uint32_t)ms;
        return true;
    }

    if (strcmp(type, "wait_for_screen") == 0) {
        jetkvm_api_wait_mode_t mode = JETKVM_API_WAIT_CHANGE;
        const cJSON *mode_item =
            cJSON_GetObjectItemCaseSensitive(object, "mode");
        if (mode_item != NULL) {
            if (!cJSON_IsString(mode_item) ||
                mode_item->valuestring[0] == '\0' ||
                !jetkvm_api_wait_mode_parse(mode_item->valuestring, false,
                                            &mode)) {
                return fail_reason(reason, capacity,
                                   "step %u: mode must be change or stable",
                                   (unsigned)index);
            }
        }
        int timeout_ms = (int)JETKVM_API_WAIT_TIMEOUT_DEFAULT_MS;
        int stable_ms = (int)JETKVM_API_WAIT_STABLE_DEFAULT_MS;
        if (!parse_optional_int(object, "timeout_ms", 0,
                                JETKVM_API_WAIT_TIMEOUT_MAX_MS,
                                (int)JETKVM_API_WAIT_TIMEOUT_DEFAULT_MS,
                                &timeout_ms, index, reason, capacity) ||
            !parse_optional_int(object, "stable_ms", 0,
                                JETKVM_API_WAIT_TIMEOUT_MAX_MS,
                                (int)JETKVM_API_WAIT_STABLE_DEFAULT_MS,
                                &stable_ms, index, reason, capacity)) {
            return false;
        }
        uint16_t threshold = JETKVM_API_WAIT_THRESHOLD_DEFAULT_PERMILLE;
        const cJSON *threshold_item =
            cJSON_GetObjectItemCaseSensitive(object, "threshold");
        if (threshold_item != NULL) {
            if (!cJSON_IsNumber(threshold_item) ||
                !jetkvm_api_threshold_from_double(threshold_item->valuedouble,
                                                  &threshold)) {
                return fail_reason(reason, capacity,
                                   "step %u: threshold must be 0 to 100",
                                   (unsigned)index);
            }
        }
        jetkvm_api_on_timeout_t on_timeout = JETKVM_API_ON_TIMEOUT_STOP;
        const cJSON *on_timeout_item =
            cJSON_GetObjectItemCaseSensitive(object, "on_timeout");
        if (on_timeout_item != NULL) {
            if (!cJSON_IsString(on_timeout_item)) {
                return fail_reason(reason, capacity,
                                   "step %u: on_timeout must be stop or "
                                   "continue",
                                   (unsigned)index);
            }
            if (strcmp(on_timeout_item->valuestring, "stop") == 0) {
                on_timeout = JETKVM_API_ON_TIMEOUT_STOP;
            } else if (strcmp(on_timeout_item->valuestring, "continue") == 0) {
                on_timeout = JETKVM_API_ON_TIMEOUT_CONTINUE;
            } else {
                return fail_reason(reason, capacity,
                                   "step %u: on_timeout must be stop or "
                                   "continue",
                                   (unsigned)index);
            }
        }
        if (!parse_shot_opts(object, index,
                             &step->data.wait_for_screen.has_region,
                             &step->data.wait_for_screen.region,
                             &step->data.wait_for_screen.full_size,
                             &step->data.wait_for_screen.quality,
                             reason, capacity)) {
            return false;
        }
        step->type = JETKVM_API_ACTION_WAIT_FOR_SCREEN;
        step->data.wait_for_screen.mode = mode;
        step->data.wait_for_screen.on_timeout = on_timeout;
        step->data.wait_for_screen.timeout_ms = (uint32_t)timeout_ms;
        step->data.wait_for_screen.stable_ms = (uint32_t)stable_ms;
        step->data.wait_for_screen.threshold_permille = threshold;
        if (step->data.wait_for_screen.has_region) {
            batch->needs_screen = true;
        }
        return true;
    }

    if (strcmp(type, "screenshot") == 0) {
        if (!parse_shot_opts(object, index,
                             &step->data.screenshot.has_region,
                             &step->data.screenshot.region,
                             &step->data.screenshot.full_size,
                             &step->data.screenshot.quality,
                             reason, capacity)) {
            return false;
        }
        step->type = JETKVM_API_ACTION_SCREENSHOT;
        if (step->data.screenshot.has_region) {
            batch->needs_screen = true;
        }
        return true;
    }

    return fail_reason(reason, capacity, "step %u: unknown action type: %s",
                       (unsigned)index, type);
}

bool jetkvm_api_actions_parse(const cJSON *params,
                              jetkvm_api_key_usage_fn key_usage,
                              jetkvm_api_text_validate_fn text_validate,
                              void *text_ctx,
                              jetkvm_api_action_batch_t *batch,
                              char *reason, size_t capacity)
{
    if (batch == NULL || key_usage == NULL) {
        return fail_reason(reason, capacity, "invalid batch arguments");
    }
    memset(batch, 0, sizeof(*batch));
    if (!cJSON_IsObject(params)) {
        return fail_reason(reason, capacity, "params must be an object");
    }

    const cJSON *space_item =
        cJSON_GetObjectItemCaseSensitive(params, "coordinate_space");
    if (space_item != NULL) {
        if (!cJSON_IsString(space_item)) {
            return fail_reason(reason, capacity,
                               "coordinate_space must be default or full");
        }
        if (strcmp(space_item->valuestring, "default") == 0) {
            batch->coord_space = JETKVM_API_COORD_DEFAULT;
        } else if (strcmp(space_item->valuestring, "full") == 0) {
            batch->coord_space = JETKVM_API_COORD_FULL;
        } else {
            return fail_reason(reason, capacity,
                               "coordinate_space must be default or full");
        }
    }

    const cJSON *img_w =
        cJSON_GetObjectItemCaseSensitive(params, "image_width");
    const cJSON *img_h =
        cJSON_GetObjectItemCaseSensitive(params, "image_height");
    if ((img_w != NULL) != (img_h != NULL)) {
        return fail_reason(reason, capacity,
                           "image_width and image_height must both be provided");
    }
    if (img_w != NULL) {
        int64_t width = 0;
        int64_t height = 0;
        if (!json_int_in_range(img_w, 1, JETKVM_API_ACTION_MAX_IMAGE_DIM,
                               &width) ||
            !json_int_in_range(img_h, 1, JETKVM_API_ACTION_MAX_IMAGE_DIM,
                               &height)) {
            return fail_reason(
                reason, capacity,
                "image_width and image_height must be integers from 1 to %d",
                JETKVM_API_ACTION_MAX_IMAGE_DIM);
        }
        batch->image_width = (int)width;
        batch->image_height = (int)height;
    }

    const cJSON *actions = cJSON_GetObjectItemCaseSensitive(params, "actions");
    if (!cJSON_IsArray(actions)) {
        return fail_reason(reason, capacity, "actions must be an array");
    }
    const int size = cJSON_GetArraySize(actions);
    if (size < 1 || size > (int)JETKVM_API_ACTIONS_MAX_STEPS) {
        return fail_reason(reason, capacity,
                           "actions must have 1 to %u steps",
                           (unsigned)JETKVM_API_ACTIONS_MAX_STEPS);
    }

    size_t index = 0U;
    for (const cJSON *item = actions->child; item != NULL; item = item->next) {
        if (!parse_step(item, index + 1U, key_usage, text_validate, text_ctx,
                        batch, &batch->steps[index], reason, capacity)) {
            return false;
        }
        index++;
    }
    batch->count = index;
    return true;
}

unsigned jetkvm_api_action_step_number(size_t index)
{
    return (unsigned)index + 1U;
}

void jetkvm_api_action_timeout_error(unsigned step_number, unsigned total,
                                     uint32_t timeout_ms,
                                     jetkvm_api_error_t *error)
{
    if (error == NULL) {
        return;
    }
    error->status = 504;
    error->code = JETKVM_API_ERROR_SCREEN_TIMEOUT;
    snprintf(error->message, sizeof(error->message),
             "step %u of %u (wait_for_screen) timed out after %u ms; "
             "the batch stopped",
             step_number, total, (unsigned)timeout_ms);
}

bool jetkvm_api_returned_image_captures(
    const jetkvm_api_returned_image_hold_t *hold,
    jetkvm_api_action_type_t type)
{
    if (hold == NULL) {
        return false;
    }
    if (type == JETKVM_API_ACTION_SCREENSHOT) {
        return true;
    }
    if (type == JETKVM_API_ACTION_WAIT_FOR_SCREEN) {
        return hold->source != JETKVM_API_RETURNED_IMAGE_SCREENSHOT;
    }
    return false;
}

void jetkvm_api_returned_image_note(jetkvm_api_returned_image_hold_t *hold,
                                    jetkvm_api_action_type_t type,
                                    size_t step_index)
{
    if (hold == NULL ||
        !jetkvm_api_returned_image_captures(hold, type)) {
        return;
    }
    hold->step_index = step_index;
    hold->source = type == JETKVM_API_ACTION_SCREENSHOT ?
        JETKVM_API_RETURNED_IMAGE_SCREENSHOT :
        JETKVM_API_RETURNED_IMAGE_WAIT;
}
