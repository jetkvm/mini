/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#ifndef JETKVM_API_ACTIONS_H
#define JETKVM_API_ACTIONS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "jetkvm_api_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JETKVM_API_ACTIONS_MAX_STEPS 32U
#define JETKVM_API_ACTION_MAX_WAIT_MS 30000U
#define JETKVM_API_ACTION_MAX_TYPE_TEXT 2000U
#define JETKVM_API_ACTION_MAX_REPEAT 50
#define JETKVM_API_ACTION_MAX_SCROLL 30
#define JETKVM_API_ACTION_MAX_IMAGE_DIM 7680

typedef enum {
    JETKVM_API_COORD_DEFAULT = 0,
    JETKVM_API_COORD_FULL,
} jetkvm_api_coord_space_t;

typedef enum {
    JETKVM_API_ON_TIMEOUT_STOP = 0,
    JETKVM_API_ON_TIMEOUT_CONTINUE,
} jetkvm_api_on_timeout_t;

typedef enum {
    JETKVM_API_ACTION_TYPE_TEXT = 0,
    JETKVM_API_ACTION_PRESS_KEY,
    JETKVM_API_ACTION_KEY_DOWN,
    JETKVM_API_ACTION_KEY_UP,
    JETKVM_API_ACTION_CLICK,
    JETKVM_API_ACTION_MOVE_MOUSE,
    JETKVM_API_ACTION_SCROLL,
    JETKVM_API_ACTION_WAIT_MS,
    JETKVM_API_ACTION_WAIT_FOR_SCREEN,
    JETKVM_API_ACTION_SCREENSHOT,
} jetkvm_api_action_type_t;

typedef struct {
    jetkvm_api_action_type_t type;
    union {
        struct {
            const char *text;
            size_t size;
            size_t characters;
        } type_text;
        struct {
            const char *keys_text;
            uint8_t modifier;
            uint8_t keys[6];
            int repeat;
        } press_key;
        struct {
            const char *keys_text;
            uint8_t modifier;
            uint8_t keys[6];
        } key_down;
        struct {
            const char *keys_text;
            uint8_t modifier;
            uint8_t keys[6];
            bool release_all;
        } key_up;
        struct {
            int x;
            int y;
            uint8_t button_mask;
            int count;
            const char *button_name;
        } click;
        struct {
            int x;
            int y;
        } move_mouse;
        struct {
            int x;
            int y;
            int8_t wheel_x;
            int8_t wheel_y;
            int amount;
            const char *direction_name;
        } scroll;
        struct {
            uint32_t ms;
        } wait_ms;
        struct {
            jetkvm_api_wait_mode_t mode;
            jetkvm_api_on_timeout_t on_timeout;
            uint32_t timeout_ms;
            uint32_t stable_ms;
            uint16_t threshold_permille;
            bool has_region;
            jetkvm_api_region_t region;
            bool full_size;
            uint8_t quality;
        } wait_for_screen;
        struct {
            bool has_region;
            jetkvm_api_region_t region;
            bool full_size;
            uint8_t quality;
        } screenshot;
    } data;
} jetkvm_api_action_step_t;

typedef struct {
    jetkvm_api_coord_space_t coord_space;
    int image_width;
    int image_height;
    size_t count;
    bool needs_pointer;
    bool needs_screen;
    jetkvm_api_action_step_t steps[JETKVM_API_ACTIONS_MAX_STEPS];
} jetkvm_api_action_batch_t;

typedef struct {
    uint8_t modifier;
    uint8_t keys[6];
    bool dirty;
} jetkvm_api_key_hold_t;

typedef bool (*jetkvm_api_text_validate_fn)(const char *text, size_t size,
                                            void *ctx, char *reason,
                                            size_t reason_capacity);

const char *jetkvm_api_action_type_name(jetkvm_api_action_type_t type);

bool jetkvm_api_action_point(const jetkvm_api_screen_t *screen,
                             jetkvm_api_coord_space_t space,
                             int image_width, int image_height,
                             int x, int y, jetkvm_api_point_t *point);

bool jetkvm_api_key_hold_down(jetkvm_api_key_hold_t *hold, uint8_t modifier,
                              const uint8_t keys[6]);
void jetkvm_api_key_hold_up(jetkvm_api_key_hold_t *hold, uint8_t modifier,
                            const uint8_t keys[6]);
void jetkvm_api_key_hold_clear(jetkvm_api_key_hold_t *hold);
bool jetkvm_api_key_hold_active(const jetkvm_api_key_hold_t *hold);

/* 1-based step number. Messages, stopped_at, and results[].step all use it. */
unsigned jetkvm_api_action_step_number(size_t index);

/* step_number is jetkvm_api_action_step_number(), not a 0-based index. */
void jetkvm_api_action_timeout_error(unsigned step_number, unsigned total,
                                     uint32_t timeout_ms,
                                     jetkvm_api_error_t *error);

typedef enum {
    JETKVM_API_RETURNED_IMAGE_NONE = 0,
    JETKVM_API_RETURNED_IMAGE_WAIT,
    JETKVM_API_RETURNED_IMAGE_SCREENSHOT,
} jetkvm_api_returned_image_t;

/* Which JPEG MCP may return. At most one frame is kept. A screenshot step
 * replaces it; a later wait_for_screen must not. */
typedef struct {
    jetkvm_api_returned_image_t source;
    size_t step_index;
} jetkvm_api_returned_image_hold_t;

bool jetkvm_api_returned_image_captures(
    const jetkvm_api_returned_image_hold_t *hold,
    jetkvm_api_action_type_t type);
void jetkvm_api_returned_image_note(jetkvm_api_returned_image_hold_t *hold,
                                    jetkvm_api_action_type_t type,
                                    size_t step_index);

/* Validates the whole batch upfront before any step executes. Text pointers
 * inside batch borrow from params, which must stay alive during execution. */
bool jetkvm_api_actions_parse(const cJSON *params,
                              jetkvm_api_key_usage_fn key_usage,
                              jetkvm_api_text_validate_fn text_validate,
                              void *text_ctx,
                              jetkvm_api_action_batch_t *batch,
                              char *reason, size_t reason_capacity);

#ifdef __cplusplus
}
#endif

#endif /* JETKVM_API_ACTIONS_H */
