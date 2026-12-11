/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "control_protocol_internal.h"
#include "jetkvm_keyboard_layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const jetkvm_edid_context_t *edid_context(
    const jetkvm_control_context_t *context)
{
    if (context && (context->edid.get || context->edid.set || context->edid.get_preset)) {
        return &context->edid;
    }
    return &s_default_edid;
}

bool rpc_get_edid_presets(const jetkvm_control_context_t *context,
                           const cJSON *params,
                           rpc_dispatch_result_t *dispatch)
{
    (void)params;
    const jetkvm_edid_context_t *control = edid_context(context);
    cJSON *result = cJSON_CreateArray();
    if (!result) {
        return false;
    }
    for (size_t index = 0U; ; ++index) {
        const char *name = NULL;
        char edid[JETKVM_CONTROL_EDID_HEX_CAPACITY] = { 0 };
        if (!control->get_preset ||
            !control->get_preset(index, &name, edid, sizeof(edid), control->ctx)) {
            cJSON_Delete(result);
            dispatch->error_code = -32603;
            dispatch->error_message = "Internal error";
            dispatch->error_data = "EDID presets unavailable";
            return true;
        }
        if (!name) {
            dispatch->result = result;
            return true;
        }
        cJSON *preset = cJSON_CreateObject();
        if (!preset || !cJSON_AddStringToObject(preset, "name", name) ||
            !cJSON_AddStringToObject(preset, "edid", edid) ||
            !cJSON_AddItemToArray(result, preset)) {
            cJSON_Delete(preset);
            cJSON_Delete(result);
            return false;
        }
    }
}

bool rpc_get_edid(const jetkvm_control_context_t *context,
                         const cJSON *params,
                         rpc_dispatch_result_t *dispatch)
{
    (void)params;
    const jetkvm_edid_context_t *control = edid_context(context);
    char edid[JETKVM_CONTROL_EDID_HEX_CAPACITY] = { 0 };
    size_t length = 0U;
    if (!control->get ||
        !control->get(edid, sizeof(edid), control->ctx) ||
        !memchr(edid, '\0', sizeof(edid))) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "EDID control unavailable";
        return true;
    }
    length = strlen(edid);
    if (length != 256U && length != 512U) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Invalid active EDID";
        return true;
    }
    dispatch->result = cJSON_CreateString(edid);
    return dispatch->result != NULL;
}

bool rpc_set_edid(const jetkvm_control_context_t *context,
                         const cJSON *params,
                         rpc_dispatch_result_t *dispatch)
{
    const cJSON *edid = cJSON_IsObject(params) ?
        cJSON_GetObjectItemCaseSensitive(params, "edid") : NULL;
    if (!cJSON_IsString(edid) || !edid->valuestring) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "edid must be a hexadecimal string";
        return true;
    }
    size_t length = strlen(edid->valuestring);
    if (length != 256U && length != 512U) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "edid must contain one or two 128-byte blocks";
        return true;
    }
    for (size_t i = 0U; i < length; ++i) {
        const unsigned char value = (unsigned char)edid->valuestring[i];
        if (!((value >= '0' && value <= '9') ||
              (value >= 'a' && value <= 'f') ||
              (value >= 'A' && value <= 'F'))) {
            dispatch->error_code = -32602;
            dispatch->error_message = "Invalid params";
            dispatch->error_data = "edid contains a non-hexadecimal character";
            return true;
        }
    }

    const jetkvm_edid_context_t *control = edid_context(context);
    if (!control->set) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "EDID control unavailable";
        return true;
    }
    switch (control->set(edid->valuestring, control->ctx)) {
    case JETKVM_EDID_CHANGE_ACCEPTED:
        dispatch->result = cJSON_CreateNull();
        return dispatch->result != NULL;
    case JETKVM_EDID_CHANGE_INVALID:
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "EDID is unsupported on this device";
        return true;
    case JETKVM_EDID_CHANGE_BUSY:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "EDID control is busy";
        return true;
    case JETKVM_EDID_CHANGE_UNAVAILABLE:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "EDID control unavailable";
        return true;
    case JETKVM_EDID_CHANGE_FAILED:
    default:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Failed to apply EDID";
        return true;
    }
}

const jetkvm_host_display_idle_context_t *host_display_idle_context(
    const jetkvm_control_context_t *context)
{
    if (context &&
        (context->host_display_idle.get || context->host_display_idle.set)) {
        return &context->host_display_idle;
    }
    return &s_default_host_display_idle;
}

bool rpc_get_host_display_idle(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    (void)params;
    const jetkvm_host_display_idle_context_t *control =
        host_display_idle_context(context);
    bool enabled = false;
    if (!control->get || !control->get(&enabled, control->ctx)) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Host display idle control unavailable";
        return true;
    }
    cJSON *result = cJSON_CreateObject();
    if (!result || !cJSON_AddBoolToObject(result, "enabled", enabled)) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

bool rpc_set_host_display_idle(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    const cJSON *enabled = cJSON_IsObject(params) ?
        cJSON_GetObjectItemCaseSensitive(params, "enabled") : NULL;
    if (!cJSON_IsBool(enabled)) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "enabled must be a boolean";
        return true;
    }
    const jetkvm_host_display_idle_context_t *control =
        host_display_idle_context(context);
    if (!control->set) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Host display idle control unavailable";
        return true;
    }
    switch (control->set(cJSON_IsTrue(enabled), control->ctx)) {
    case JETKVM_HOST_DISPLAY_IDLE_CHANGE_ACCEPTED:
        dispatch->result = cJSON_CreateNull();
        return dispatch->result != NULL;
    case JETKVM_HOST_DISPLAY_IDLE_CHANGE_UNAVAILABLE:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Host display idle control unavailable";
        return true;
    case JETKVM_HOST_DISPLAY_IDLE_CHANGE_FAILED:
    default:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Failed to save host display idle mode";
        return true;
    }
}

const jetkvm_video_sleep_context_t *video_sleep_context(
    const jetkvm_control_context_t *context)
{
    if (context && (context->video_sleep.get || context->video_sleep.set)) {
        return &context->video_sleep;
    }
    return &s_default_video_sleep;
}

bool rpc_get_video_sleep_mode(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    (void)params;
    const jetkvm_video_sleep_context_t *control =
        video_sleep_context(context);
    bool enabled = false;
    int32_t duration = -1;
    if (!control->get) {
        cJSON *unsupported = cJSON_CreateObject();
        if (!unsupported ||
            !cJSON_AddBoolToObject(unsupported, "supported", false) ||
            !cJSON_AddBoolToObject(unsupported, "enabled", false) ||
            !cJSON_AddNumberToObject(unsupported, "duration", -1)) {
            cJSON_Delete(unsupported);
            return false;
        }
        dispatch->result = unsupported;
        return true;
    }
    if (!control->get(&enabled, &duration, control->ctx)) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Video sleep mode unavailable";
        return true;
    }
    cJSON *result = cJSON_CreateObject();
    if (!result || !cJSON_AddBoolToObject(result, "supported", true) ||
        !cJSON_AddBoolToObject(result, "enabled", enabled) ||
        !cJSON_AddNumberToObject(result, "duration", duration)) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

bool rpc_set_video_sleep_mode(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    const cJSON *duration_item = cJSON_IsObject(params) ?
        cJSON_GetObjectItemCaseSensitive(params, "duration") : NULL;
    if (!cJSON_IsNumber(duration_item) ||
        !isfinite(duration_item->valuedouble) ||
        floor(duration_item->valuedouble) != duration_item->valuedouble ||
        duration_item->valuedouble > (double)INT32_MAX) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "duration must be an integer number of seconds";
        return true;
    }
    int32_t duration = duration_item->valuedouble < 0.0 ? -1 :
        (int32_t)duration_item->valuedouble;
    const jetkvm_video_sleep_context_t *control =
        video_sleep_context(context);
    if (!control->set) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Video sleep mode unavailable";
        return true;
    }
    switch (control->set(duration, control->ctx)) {
    case JETKVM_VIDEO_SLEEP_CHANGE_ACCEPTED:
        dispatch->result = cJSON_CreateNull();
        return dispatch->result != NULL;
    case JETKVM_VIDEO_SLEEP_CHANGE_INVALID:
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "Unsupported video sleep duration";
        return true;
    case JETKVM_VIDEO_SLEEP_CHANGE_UNAVAILABLE:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Video sleep mode unavailable";
        return true;
    case JETKVM_VIDEO_SLEEP_CHANGE_FAILED:
    default:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Failed to save video sleep mode";
        return true;
    }
}

const jetkvm_keyboard_layout_context_t *keyboard_layout_context(
    const jetkvm_control_context_t *context)
{
    if (context && (context->keyboard_layout.get ||
                    context->keyboard_layout.set)) {
        return &context->keyboard_layout;
    }
    return &s_default_keyboard_layout;
}

bool rpc_get_keyboard_layout(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    (void)params;
    const jetkvm_keyboard_layout_context_t *layout_context =
        keyboard_layout_context(context);
    char layout[JETKVM_CONTROL_KEYBOARD_LAYOUT_CAPACITY] = { 0 };
    if (!layout_context->get ||
        !layout_context->get(layout, sizeof(layout), layout_context->ctx) ||
        !layout[0] || !memchr(layout, '\0', sizeof(layout))) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Keyboard layout unavailable";
        return true;
    }
    dispatch->result = cJSON_CreateString(layout);
    return dispatch->result != NULL;
}

bool rpc_get_keyboard_layouts(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    (void)context;
    (void)params;
    cJSON *layouts = cJSON_CreateArray();
    for (size_t i = 0U; layouts && i < jetkvm_keyboard_layout_count(); ++i) {
        const jetkvm_keyboard_layout_t *layout = jetkvm_keyboard_layout_at(i);
        cJSON *entry = cJSON_CreateObject();
        if (!entry || !cJSON_AddItemToArray(layouts, entry)) {
            cJSON_Delete(entry);
            cJSON_Delete(layouts);
            return false;
        }
        if (!cJSON_AddStringToObject(entry, "id",
                                     jetkvm_keyboard_layout_id(layout)) ||
            !cJSON_AddStringToObject(entry, "name",
                                     jetkvm_keyboard_layout_name(layout))) {
            cJSON_Delete(layouts);
            return false;
        }
    }
    dispatch->result = layouts;
    return dispatch->result != NULL;
}

static jetkvm_keyboard_system_t typing_system(
    const jetkvm_keyboard_layout_context_t *layout_context)
{
    jetkvm_keyboard_system_t system = JETKVM_KEYBOARD_SYSTEM_WINDOWS;
    if (layout_context->reported_target_system &&
        layout_context->reported_target_system(&system,
                                               layout_context->ctx)) {
        return system;
    }
    if (!layout_context->get_target_system ||
        !layout_context->get_target_system(&system, layout_context->ctx)) {
        return JETKVM_KEYBOARD_SYSTEM_WINDOWS;
    }
    return system;
}

const jetkvm_keyboard_layout_t *jetkvm_control_typing_layout(
    const jetkvm_control_context_t *context, jetkvm_keyboard_system_t *system)
{
    const jetkvm_keyboard_layout_context_t *layout_context =
        keyboard_layout_context(context);
    char current[JETKVM_CONTROL_KEYBOARD_LAYOUT_CAPACITY] = { 0 };
    if (!layout_context->get ||
        !layout_context->get(current, sizeof(current), layout_context->ctx) ||
        !memchr(current, '\0', sizeof(current))) {
        return NULL;
    }
    jetkvm_keyboard_system_t typing = typing_system(layout_context);
    if (system) {
        *system = typing;
    }
    return jetkvm_keyboard_layout_on_system(
        jetkvm_keyboard_layout_find_or_en_us(current), typing);
}

bool rpc_get_keyboard_layout_data(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    const cJSON *id = rpc_param(params, "id");
    if (id && !cJSON_IsString(id)) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "id must be a string";
        return true;
    }
    const jetkvm_keyboard_layout_t *layout = NULL;
    if (id) {
        layout = jetkvm_keyboard_layout_on_system(
            jetkvm_keyboard_layout_find(id->valuestring),
            typing_system(keyboard_layout_context(context)));
    } else {
        layout = jetkvm_control_typing_layout(context, NULL);
        if (!layout) {
            dispatch->error_code = -32603;
            dispatch->error_message = "Internal error";
            dispatch->error_data = "Keyboard layout unavailable";
            return true;
        }
    }
    if (!layout) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "Unsupported keyboard layout";
        return true;
    }
    size_t length = jetkvm_keyboard_layout_json(layout, NULL, 0U);
    char *json = malloc(length + 1U);
    if (!json) {
        return false;
    }
    (void)jetkvm_keyboard_layout_json(layout, json, length + 1U);
    dispatch->result = cJSON_CreateRaw(json);
    free(json);
    return dispatch->result != NULL;
}

bool rpc_set_keyboard_layout(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    const cJSON *layout = cJSON_IsObject(params) ?
        cJSON_GetObjectItemCaseSensitive(params, "layout") : NULL;
    if (!cJSON_IsString(layout) || !layout->valuestring[0]) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "layout must be a non-empty string";
        return true;
    }
    if (!jetkvm_keyboard_layout_find(layout->valuestring)) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "Unsupported keyboard layout";
        return true;
    }

    const jetkvm_keyboard_layout_context_t *layout_context =
        keyboard_layout_context(context);
    if (!layout_context->set) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Keyboard layout unavailable";
        return true;
    }
    switch (layout_context->set(layout->valuestring, layout_context->ctx)) {
    case JETKVM_KEYBOARD_LAYOUT_CHANGE_ACCEPTED:
        dispatch->result = cJSON_CreateNull();
        return dispatch->result != NULL;
    case JETKVM_KEYBOARD_LAYOUT_CHANGE_INVALID:
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "Unsupported keyboard layout";
        return true;
    default:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Failed to save keyboard layout";
        return true;
    }
}

bool rpc_get_keyboard_target_system(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    (void)params;
    const jetkvm_keyboard_layout_context_t *layout_context =
        keyboard_layout_context(context);
    jetkvm_keyboard_system_t system = JETKVM_KEYBOARD_SYSTEM_WINDOWS;
    const char *name = NULL;
    if (!layout_context->get_target_system ||
        !layout_context->get_target_system(&system, layout_context->ctx) ||
        !(name = jetkvm_keyboard_system_name(system))) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Keyboard target system unavailable";
        return true;
    }
    dispatch->result = cJSON_CreateString(name);
    return dispatch->result != NULL;
}

bool rpc_set_keyboard_target_system(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    const cJSON *name = rpc_param(params, "system");
    jetkvm_keyboard_system_t system;
    if (!cJSON_IsString(name) ||
        !jetkvm_keyboard_system_from_name(name->valuestring, &system)) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "system must be windows, linux or macos";
        return true;
    }
    const jetkvm_keyboard_layout_context_t *layout_context =
        keyboard_layout_context(context);
    if (!layout_context->set_target_system) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Keyboard target system unavailable";
        return true;
    }
    switch (layout_context->set_target_system(system, layout_context->ctx)) {
    case JETKVM_KEYBOARD_LAYOUT_CHANGE_ACCEPTED:
        dispatch->result = cJSON_CreateNull();
        return dispatch->result != NULL;
    case JETKVM_KEYBOARD_LAYOUT_CHANGE_INVALID:
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "system must be windows, linux or macos";
        return true;
    default:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Failed to save keyboard target system";
        return true;
    }
}


static bool display_result(rpc_dispatch_result_t *dispatch, const char *error)
{
    if (error) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = error;
        return true;
    }
    dispatch->result = cJSON_CreateNull();
    return dispatch->result != NULL;
}

bool rpc_get_backlight_settings(const jetkvm_control_context_t *context,
    const cJSON *params, rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (!require_no_rpc_params(params, dispatch)) return true;
    jetkvm_backlight_settings_t settings;
    const jetkvm_local_display_context_t *display = &s_default_local_display;
    if (!display->get_backlight || !display->get_backlight(&settings, display->ctx))
        return display_result(dispatch, "Local display unavailable");
    cJSON *result = cJSON_CreateObject();
    if (!result || !cJSON_AddNumberToObject(result, "max_brightness", settings.max_brightness) ||
        !cJSON_AddNumberToObject(result, "dim_after", settings.dim_after) ||
        !cJSON_AddNumberToObject(result, "off_after", settings.off_after)) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

static const cJSON *display_params(const cJSON *params)
{
    if (!cJSON_IsObject(params) || !params->child || params->child->next ||
        !params->child->string || strcmp(params->child->string, "params")) return NULL;
    return cJSON_IsObject(params->child) ? params->child : NULL;
}

bool rpc_set_backlight_settings(const jetkvm_control_context_t *context,
    const cJSON *params, rpc_dispatch_result_t *dispatch)
{
    (void)context;
    const cJSON *value = display_params(params);
    int64_t brightness, dim, off;
    if (!value || cJSON_GetArraySize(value) != 3 ||
        !json_integer_in_range(cJSON_GetObjectItemCaseSensitive(value, "max_brightness"), 0, 255, &brightness) ||
        !json_integer_in_range(cJSON_GetObjectItemCaseSensitive(value, "dim_after"), 0, INT32_MAX, &dim) ||
        !json_integer_in_range(cJSON_GetObjectItemCaseSensitive(value, "off_after"), 0, INT32_MAX, &off)) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "params requires integer max_brightness (0..255) and dim_after/off_after seconds (0..2147483647)";
        return true;
    }
    const jetkvm_backlight_settings_t settings = {brightness, dim, off};
    const jetkvm_local_display_context_t *display = &s_default_local_display;
    return display_result(dispatch, display->set_backlight ?
        display->set_backlight(&settings, display->ctx) : "Local display unavailable");
}

bool rpc_get_display_rotation(const jetkvm_control_context_t *context,
    const cJSON *params, rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (!require_no_rpc_params(params, dispatch)) return true;
    uint16_t rotation;
    const jetkvm_local_display_context_t *display = &s_default_local_display;
    if (!display->get_rotation || !display->get_rotation(&rotation, display->ctx))
        return display_result(dispatch, "Local display unavailable");
    const char *text = rotation == 0 ? "0" : rotation == 90 ? "90" : rotation == 180 ? "180" : "270";
    cJSON *result = cJSON_CreateObject();
    if (!result || !cJSON_AddStringToObject(result, "rotation", text)) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

bool rpc_set_display_rotation(const jetkvm_control_context_t *context,
    const cJSON *params, rpc_dispatch_result_t *dispatch)
{
    (void)context;
    const cJSON *value = display_params(params);
    const cJSON *rotation = cJSON_GetObjectItemCaseSensitive(value, "rotation");
    const char *text = cJSON_IsString(rotation) ? rotation->valuestring : "";
    int degrees = !strcmp(text, "0") ? 0 : !strcmp(text, "90") ? 90 :
                  !strcmp(text, "180") ? 180 : !strcmp(text, "270") ? 270 : -1;
    if (!value || cJSON_GetArraySize(value) != 1 || degrees < 0) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "params.rotation must be 0, 90, 180 or 270 as a string";
        return true;
    }
    const jetkvm_local_display_context_t *display = &s_default_local_display;
    return display_result(dispatch, display->set_rotation ?
        display->set_rotation(degrees, display->ctx) : "Local display unavailable");
}

/* "HH:MM", 00:00 to 23:59, as a minute of the day. */
static bool minute_of_day(const cJSON *item, uint16_t *minute)
{
    const char *text = cJSON_IsString(item) ? item->valuestring : NULL;
    if (!text || strlen(text) != 5U || text[2] != ':') return false;
    for (size_t i = 0; i < 5U; ++i) {
        if (i != 2U && (text[i] < '0' || text[i] > '9')) return false;
    }
    unsigned hour = (unsigned)(text[0] - '0') * 10U + (unsigned)(text[1] - '0');
    unsigned minutes = (unsigned)(text[3] - '0') * 10U + (unsigned)(text[4] - '0');
    if (hour > 23U || minutes > 59U) return false;
    *minute = (uint16_t)(hour * 60U + minutes);
    return true;
}

static bool add_window(cJSON *result, const char *name, const jetkvm_display_window_t *window)
{
    char start[16], end[16];
    snprintf(start, sizeof(start), "%02u:%02u", window->start_minute / 60U, window->start_minute % 60U);
    snprintf(end, sizeof(end), "%02u:%02u", window->end_minute / 60U, window->end_minute % 60U);
    cJSON *item = cJSON_AddObjectToObject(result, name);
    return item && cJSON_AddBoolToObject(item, "enabled", window->enabled) &&
           cJSON_AddStringToObject(item, "start", start) && cJSON_AddStringToObject(item, "end", end);
}

/* {"enabled": boolean, "start": "HH:MM", "end": "HH:MM"}, the times not equal. */
static bool read_window(const cJSON *item, jetkvm_display_window_t *window)
{
    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(item, "enabled");
    if (!cJSON_IsObject(item) || cJSON_GetArraySize(item) != 3 || !cJSON_IsBool(enabled) ||
        !minute_of_day(cJSON_GetObjectItemCaseSensitive(item, "start"), &window->start_minute) ||
        !minute_of_day(cJSON_GetObjectItemCaseSensitive(item, "end"), &window->end_minute) ||
        window->start_minute == window->end_minute) return false;
    window->enabled = cJSON_IsTrue(enabled);
    return true;
}

bool rpc_get_display_schedule(const jetkvm_control_context_t *context,
    const cJSON *params, rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (!require_no_rpc_params(params, dispatch)) return true;
    jetkvm_display_schedule_t schedule;
    const jetkvm_local_display_context_t *display = &s_default_local_display;
    if (!display->get_schedule || !display->get_schedule(&schedule, display->ctx) ||
        !memchr(schedule.timezone, '\0', sizeof(schedule.timezone)) ||
        schedule.dim.start_minute > 1439U || schedule.dim.end_minute > 1439U ||
        schedule.off.start_minute > 1439U || schedule.off.end_minute > 1439U)
        return display_result(dispatch, "Display schedule unavailable");
    cJSON *result = cJSON_CreateObject();
    if (!result || !add_window(result, "dim", &schedule.dim) || !add_window(result, "off", &schedule.off) ||
        !cJSON_AddStringToObject(result, "timezone", schedule.timezone)) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

bool rpc_set_display_schedule(const jetkvm_control_context_t *context,
    const cJSON *params, rpc_dispatch_result_t *dispatch)
{
    (void)context;
    const cJSON *value = display_params(params);
    jetkvm_display_schedule_t schedule = {0};
    if (!value || cJSON_GetArraySize(value) != 3 ||
        !read_window(cJSON_GetObjectItemCaseSensitive(value, "dim"), &schedule.dim) ||
        !read_window(cJSON_GetObjectItemCaseSensitive(value, "off"), &schedule.off) ||
        !copy_json_string(cJSON_GetObjectItemCaseSensitive(value, "timezone"), schedule.timezone,
                          sizeof(schedule.timezone), true) ||
        ((schedule.dim.enabled || schedule.off.enabled) && schedule.timezone[0] == '\0')) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "params requires dim and off, each with enabled (boolean) and start and end "
                               "(\"HH:MM\", not equal), and timezone (\"\" only when neither is enabled)";
        return true;
    }
    const jetkvm_local_display_context_t *display = &s_default_local_display;
    return display_result(dispatch, display->set_schedule ?
        display->set_schedule(&schedule, display->ctx) : "Display schedule unavailable");
}

bool rpc_get_display_schedule_timezones(const jetkvm_control_context_t *context,
    const cJSON *params, rpc_dispatch_result_t *dispatch)
{
    (void)context;
    if (!require_no_rpc_params(params, dispatch)) return true;
    const jetkvm_local_display_context_t *display = &s_default_local_display;
    cJSON *result = cJSON_CreateArray();
    if (!result) return false;
    for (size_t index = 0U; ; ++index) {
        const char *name = NULL;
        if (!display->schedule_timezone || !display->schedule_timezone(index, &name, display->ctx)) {
            cJSON_Delete(result);
            return display_result(dispatch, "Display schedule unavailable");
        }
        if (!name) break;
        cJSON *item = cJSON_CreateString(name);
        if (!item || !cJSON_AddItemToArray(result, item)) {
            cJSON_Delete(item);
            cJSON_Delete(result);
            return false;
        }
    }
    dispatch->result = result;
    return true;
}

const jetkvm_force_1080p60_context_t *force_1080p60_context(
    const jetkvm_control_context_t *context)
{
    if (context && (context->force_1080p60.get || context->force_1080p60.set)) {
        return &context->force_1080p60;
    }
    return &s_default_force_1080p60;
}

bool rpc_get_force_1080p60(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    (void)params;
    const jetkvm_force_1080p60_context_t *control =
        force_1080p60_context(context);
    bool enabled = false;
    if (!control->get || !control->get(&enabled, control->ctx)) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "1080p60 capture control unavailable";
        return true;
    }
    cJSON *result = cJSON_CreateObject();
    if (!result || !cJSON_AddBoolToObject(result, "enabled", enabled)) {
        cJSON_Delete(result);
        return false;
    }
    dispatch->result = result;
    return true;
}

bool rpc_set_force_1080p60(
    const jetkvm_control_context_t *context, const cJSON *params,
    rpc_dispatch_result_t *dispatch)
{
    const cJSON *enabled = cJSON_IsObject(params) ?
        cJSON_GetObjectItemCaseSensitive(params, "enabled") : NULL;
    if (!cJSON_IsBool(enabled)) {
        dispatch->error_code = -32602;
        dispatch->error_message = "Invalid params";
        dispatch->error_data = "enabled must be a boolean";
        return true;
    }
    const jetkvm_force_1080p60_context_t *control =
        force_1080p60_context(context);
    if (!control->set) {
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "1080p60 capture control unavailable";
        return true;
    }
    switch (control->set(cJSON_IsTrue(enabled), control->ctx)) {
    case JETKVM_FORCE_1080P60_CHANGE_ACCEPTED:
        dispatch->result = cJSON_CreateNull();
        return dispatch->result != NULL;
    case JETKVM_FORCE_1080P60_CHANGE_UNAVAILABLE:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "1080p60 capture control unavailable";
        return true;
    case JETKVM_FORCE_1080P60_CHANGE_FAILED:
    default:
        dispatch->error_code = -32603;
        dispatch->error_message = "Internal error";
        dispatch->error_data = "Failed to save 1080p60 capture setting";
        return true;
    }
}
