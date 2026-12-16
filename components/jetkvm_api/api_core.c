/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_api_core.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ARRAY_SIZE(array) (sizeof(array) / sizeof((array)[0]))

static const char *const s_role_names[] = {
    [JETKVM_API_ROLE_VIEW] = "view",
    [JETKVM_API_ROLE_CONTROL] = "control",
    [JETKVM_API_ROLE_ADMIN] = "admin",
};

static const char *const s_view_methods[] = {
    "ping", "getDeviceID", "getDeviceCapabilities", "getKeyboardLedState",
    "getKeyDownState", "getVideoState", "getUSBState", "getJigglerState",
    "getLocalVersion", "getUsbEmulationState", "getVirtualMediaState",
    "getStorageSpace", "listStorageFiles", "getStorageDownloadState",
    "getKeyboardLayout", "getKeyboardTargetSystem",
};

static const char *const s_input_methods[] = {
    "keyboardReport", "keypressReport", "absMouseReport", "relMouseReport",
    "wheelReport", "runKeyboardMacro", "runActions",
};

static const char *const s_control_methods[] = {
    "wakeHost", "guestClipboardGet", "guestClipboardSet",
    "mountBuiltinInstaller", "unmountImage", "setJigglerState",
    "sendWOLMagicPacket", "checkMountUrl", "mountWithHTTP",
    "mountWithStorage", "startStorageDownload", "cancelStorageDownload",
    "getWakeOnLanDevices", "getKeyboardMacros",
};

/* setUsbDebuggingState opens the USB Serial/JTAG port, which reads and
 * writes the flash: it is to the Mini what developer mode is to JetKVM. */
static const char *const s_web_ui_methods[] = {
    "setVideoStreamPaused", "getApiAccess", "setApiAccessEnabled",
    "setPersonControl", "createApiToken", "revokeApiToken",
    "setUsbDebuggingState", "startCloudAdoption", "getLocalAccess",
    "setLocalAccess",
};

static bool listed(const char *const *names, size_t count, const char *name)
{
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(names[i], name) == 0) {
            return true;
        }
    }
    return false;
}

jetkvm_api_role_t jetkvm_api_role_parse(const char *name)
{
    for (size_t role = JETKVM_API_ROLE_VIEW; name != NULL &&
                                             role < ARRAY_SIZE(s_role_names);
         ++role) {
        if (strcmp(s_role_names[role], name) == 0) {
            return (jetkvm_api_role_t)role;
        }
    }
    return JETKVM_API_ROLE_NONE;
}

const char *jetkvm_api_role_name(jetkvm_api_role_t role)
{
    return role >= JETKVM_API_ROLE_VIEW && role <= JETKVM_API_ROLE_ADMIN ?
        s_role_names[role] : "";
}

bool jetkvm_api_role_allows(jetkvm_api_role_t role, jetkvm_api_role_t need)
{
    return need >= JETKVM_API_ROLE_VIEW && need <= JETKVM_API_ROLE_ADMIN &&
           role >= need && role <= JETKVM_API_ROLE_ADMIN;
}

jetkvm_api_role_t jetkvm_api_method_role(const char *method)
{
    if (method == NULL) {
        return JETKVM_API_ROLE_ADMIN;
    }
    if (listed(s_view_methods, ARRAY_SIZE(s_view_methods), method)) {
        return JETKVM_API_ROLE_VIEW;
    }
    if (listed(s_input_methods, ARRAY_SIZE(s_input_methods), method) ||
        listed(s_control_methods, ARRAY_SIZE(s_control_methods), method)) {
        return JETKVM_API_ROLE_CONTROL;
    }
    if (listed(s_web_ui_methods, ARRAY_SIZE(s_web_ui_methods), method)) {
        return JETKVM_API_ROLE_WEB_UI;
    }
    return JETKVM_API_ROLE_ADMIN;
}

bool jetkvm_api_method_is_input(const char *method)
{
    return method != NULL &&
           listed(s_input_methods, ARRAY_SIZE(s_input_methods), method);
}

void jetkvm_api_hex(const uint8_t *bytes, size_t size, char *output)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0U; i < size; ++i) {
        output[2U * i] = digits[bytes[i] >> 4U];
        output[2U * i + 1U] = digits[bytes[i] & 0x0fU];
    }
    output[2U * size] = '\0';
}

void jetkvm_api_secret_text(
    const uint8_t secret[JETKVM_API_TOKEN_SECRET_BYTES],
    char output[JETKVM_API_TOKEN_SECRET_CAPACITY])
{
    memcpy(output, "jk_", 3U);
    jetkvm_api_hex(secret, JETKVM_API_TOKEN_SECRET_BYTES, output + 3U);
}

static bool is_space(char value)
{
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

static char ascii_lower(char value)
{
    return value >= 'A' && value <= 'Z' ? (char)(value - 'A' + 'a') : value;
}

bool jetkvm_api_bearer_secret(const char *authorization, const char **secret,
                              size_t *length)
{
    static const char scheme[] = "bearer";
    if (authorization == NULL) {
        return false;
    }
    for (size_t i = 0U; i < sizeof(scheme) - 1U; ++i) {
        if (ascii_lower(authorization[i]) != scheme[i]) {
            return false;
        }
    }
    const char *cursor = authorization + sizeof(scheme) - 1U;
    if (*cursor != ' ') {
        return false;
    }
    while (is_space(*cursor)) {
        cursor++;
    }
    size_t size = strlen(cursor);
    while (size > 0U && is_space(cursor[size - 1U])) {
        size--;
    }
    if (size == 0U) {
        return false;
    }
    *secret = cursor;
    *length = size;
    return true;
}

static void time_text(int64_t unix_seconds, const char *format, char *output,
                      size_t capacity)
{
    time_t seconds = (time_t)unix_seconds;
    struct tm parts;
    output[0] = '\0';
    if (gmtime_r(&seconds, &parts) != NULL) {
        (void)strftime(output, capacity, format, &parts);
    }
}

void jetkvm_api_time_text(int64_t unix_seconds,
                          char output[JETKVM_API_TIME_CAPACITY])
{
    time_text(unix_seconds, "%Y-%m-%dT%H:%M:%SZ", output,
              JETKVM_API_TIME_CAPACITY);
}

static bool terminated(const char *text, size_t capacity)
{
    return memchr(text, '\0', capacity) != NULL;
}

bool jetkvm_api_tokens_valid(const jetkvm_api_tokens_t *tokens)
{
    if (tokens->count > JETKVM_API_TOKEN_MAX) {
        return false;
    }
    for (size_t i = 0U; i < tokens->count; ++i) {
        const jetkvm_api_token_t *token = &tokens->tokens[i];
        if (!terminated(token->id, sizeof(token->id)) ||
            strlen(token->id) != JETKVM_API_TOKEN_ID_CAPACITY - 1U ||
            !terminated(token->name, sizeof(token->name)) ||
            token->name[0] == '\0' ||
            !terminated(token->client, sizeof(token->client)) ||
            token->role < JETKVM_API_ROLE_VIEW ||
            token->role > JETKVM_API_ROLE_ADMIN ||
            token->last_used_at < 0 || token->expires_at < 0) {
            return false;
        }
    }
    return true;
}

static bool has_control_character(const char *text, size_t size)
{
    for (size_t i = 0U; i < size; ++i) {
        if ((unsigned char)text[i] < 0x20U || text[i] == 0x7f) {
            return true;
        }
    }
    return false;
}

const char *jetkvm_api_tokens_add(
    jetkvm_api_tokens_t *tokens, const char *name, const char *role,
    const char *client, int expires_in_days, bool clock_ready, int64_t now,
    const uint8_t id[JETKVM_API_TOKEN_ID_BYTES],
    const uint8_t hash[JETKVM_API_HASH_BYTES])
{
    if (name == NULL || role == NULL || client == NULL) {
        return "name, role and client must be strings";
    }
    while (is_space(*name)) {
        name++;
    }
    size_t name_size = strlen(name);
    while (name_size > 0U && is_space(name[name_size - 1U])) {
        name_size--;
    }
    if (name_size == 0U || name_size > JETKVM_API_TOKEN_NAME_MAX) {
        return "the token name must have 1 to 64 characters";
    }
    jetkvm_api_role_t parsed = jetkvm_api_role_parse(role);
    if (parsed == JETKVM_API_ROLE_NONE) {
        return "unknown role";
    }
    size_t client_size = strlen(client);
    if (client_size > JETKVM_API_TOKEN_NAME_MAX) {
        return "the client name is too long";
    }
    if (has_control_character(name, name_size) ||
        has_control_character(client, client_size)) {
        return "the token name and the client name must not have control "
               "characters";
    }
    if (expires_in_days < 0 ||
        expires_in_days > JETKVM_API_TOKEN_MAX_EXPIRY_DAYS) {
        return "expiresInDays must be 0 to 3650";
    }
    if (expires_in_days > 0 && !clock_ready) {
        return "a token with an expiry date needs the time, and the JetKVM "
               "has no time yet";
    }
    if (tokens->count >= JETKVM_API_TOKEN_MAX) {
        return "the JetKVM keeps at most 16 tokens. Revoke a token first";
    }
    jetkvm_api_token_t *token = &tokens->tokens[tokens->count];
    memset(token, 0, sizeof(*token));
    jetkvm_api_hex(id, JETKVM_API_TOKEN_ID_BYTES, token->id);
    memcpy(token->name, name, name_size);
    memcpy(token->client, client, client_size);
    token->role = (uint8_t)parsed;
    memcpy(token->hash, hash, JETKVM_API_HASH_BYTES);
    if (expires_in_days > 0) {
        token->expires_at = now + (int64_t)expires_in_days * 24 * 60 * 60;
    }
    tokens->count++;
    return NULL;
}

int jetkvm_api_tokens_find_id(const jetkvm_api_tokens_t *tokens,
                              const char *id)
{
    for (size_t i = 0U; id != NULL && i < tokens->count; ++i) {
        if (strcmp(tokens->tokens[i].id, id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

bool jetkvm_api_tokens_remove(jetkvm_api_tokens_t *tokens, const char *id)
{
    int index = jetkvm_api_tokens_find_id(tokens, id);
    if (index < 0) {
        return false;
    }
    size_t after = (size_t)tokens->count - (size_t)index - 1U;
    memmove(&tokens->tokens[index], &tokens->tokens[index + 1],
            after * sizeof(tokens->tokens[0]));
    tokens->count--;
    memset(&tokens->tokens[tokens->count], 0, sizeof(tokens->tokens[0]));
    return true;
}

int jetkvm_api_tokens_find_hash(const jetkvm_api_tokens_t *tokens,
                                const uint8_t hash[JETKVM_API_HASH_BYTES])
{
    int found = -1;
    for (size_t i = 0U; i < tokens->count; ++i) {
        uint8_t difference = 0U;
        for (size_t j = 0U; j < JETKVM_API_HASH_BYTES; ++j) {
            difference |= (uint8_t)(tokens->tokens[i].hash[j] ^ hash[j]);
        }
        if (difference == 0U) {
            found = (int)i;
        }
    }
    return found;
}

static void set_error(jetkvm_api_error_t *error, int status, int code,
                      const char *message)
{
    error->status = status;
    error->code = code;
    snprintf(error->message, sizeof(error->message), "%s", message);
}

void jetkvm_api_error_disabled(jetkvm_api_error_t *error)
{
    set_error(error, 403, JETKVM_API_ERROR_DISABLED,
              "API access is off. A person must turn it on in the JetKVM "
              "settings.");
}

void jetkvm_api_error_no_bearer(jetkvm_api_error_t *error)
{
    set_error(error, 401, JETKVM_API_ERROR_UNAUTHORIZED,
              "Send the token in the header: Authorization: Bearer <token>");
}

void jetkvm_api_error_revoked(jetkvm_api_error_t *error)
{
    set_error(error, 401, JETKVM_API_ERROR_UNAUTHORIZED,
              "The token is not valid. It was revoked or it never existed.");
}

void jetkvm_api_error_person_control(jetkvm_api_error_t *error)
{
    set_error(error, 409, JETKVM_API_ERROR_PERSON_INPUT,
              "A person has control of the keyboard and mouse. Wait and try "
              "again. Calls work again after that person selects Resume.");
}

void jetkvm_api_error_person_input(jetkvm_api_error_t *error)
{
    set_error(error, 409, JETKVM_API_ERROR_PERSON_INPUT,
              "A person is using the keyboard or mouse. Wait 5 seconds and "
              "try again.");
}

bool jetkvm_api_token_expired(const jetkvm_api_token_t *token,
                              bool clock_ready, int64_t now,
                              jetkvm_api_error_t *error)
{
    if (token->expires_at == 0) {
        return false;
    }
    error->status = 401;
    error->code = JETKVM_API_ERROR_UNAUTHORIZED;
    if (!clock_ready) {
        snprintf(error->message, sizeof(error->message),
                 "The token \"%s\" has an expiry date, and the JetKVM has no "
                 "time yet. The JetKVM gets the time from the network.",
                 token->name);
        return true;
    }
    if (now < token->expires_at) {
        error->status = 0;
        error->code = 0;
        return false;
    }
    char date[11];
    time_text(token->expires_at, "%Y-%m-%d", date, sizeof(date));
    snprintf(error->message, sizeof(error->message),
             "The token \"%s\" expired on %s. A person must create a new "
             "token in the JetKVM settings.",
             token->name, date);
    return true;
}

bool jetkvm_api_method_refused(const jetkvm_api_identity_t *identity,
                               const char *method,
                               jetkvm_api_error_t *error)
{
    jetkvm_api_role_t need = jetkvm_api_method_role(method);
    if (jetkvm_api_role_allows(identity->role, need)) {
        return false;
    }
    error->status = 403;
    error->code = JETKVM_API_ERROR_FORBIDDEN;
    if (need == JETKVM_API_ROLE_WEB_UI) {
        snprintf(error->message, sizeof(error->message),
                 "The method %.64s works only in the JetKVM web UI.", method);
    } else {
        snprintf(error->message, sizeof(error->message),
                 "The method %.64s needs the %s role. The token \"%s\" has "
                 "the %s role.",
                 method, jetkvm_api_role_name(need), identity->name,
                 jetkvm_api_role_name(identity->role));
    }
    return true;
}

void jetkvm_api_person_input_note(jetkvm_api_person_input_t *input,
                                  bool extends_only, int64_t now_us)
{
    if (extends_only && !jetkvm_api_person_input_holds(input, now_us)) {
        return;
    }
    input->seen = true;
    input->last_us = now_us;
}

bool jetkvm_api_person_input_holds(const jetkvm_api_person_input_t *input,
                                   int64_t now_us)
{
    return input->seen &&
           now_us - input->last_us < JETKVM_API_PERSON_INPUT_HOLD_US;
}

bool jetkvm_api_screen_point(const jetkvm_api_screen_t *screen, int x, int y,
                             jetkvm_api_point_t *point)
{
    if (screen->view_width <= 0 || screen->view_height <= 0 ||
        screen->source_width <= 0 || screen->source_height <= 0 || x < 0 ||
        y < 0 || x >= screen->view_width || y >= screen->view_height) {
        return false;
    }
    const int64_t shown_x = (2 * (int64_t)x + 1) * screen->shown_width;
    const int64_t shown_y = (2 * (int64_t)y + 1) * screen->shown_height;
    const int64_t span_x = 2 * (int64_t)screen->view_width;
    const int64_t span_y = 2 * (int64_t)screen->view_height;
    const int64_t whole_x = span_x * screen->source_width;
    const int64_t whole_y = span_y * screen->source_height;
    point->hid_x = (int)(shown_x * JETKVM_API_ABS_MOUSE_MAX / whole_x);
    point->hid_y = (int)(shown_y * JETKVM_API_ABS_MOUSE_MAX / whole_y);
    point->screen_x = (int)(shown_x / span_x);
    point->screen_y = (int)(shown_y / span_y);
    point->pointer_x_ppm = (int)(shown_x * 1000000 / whole_x);
    point->pointer_y_ppm = (int)(shown_y * 1000000 / whole_y);
    return true;
}

static int minimum(int left, int right)
{
    return left < right ? left : right;
}

static int maximum(int left, int right)
{
    return left > right ? left : right;
}

static void source_span(int start, int size, int view, int shown,
                        int *source_start, int *source_size)
{
    const int64_t first = (int64_t)start * shown / view;
    const int64_t end = ((int64_t)(start + size) * shown + view - 1) / view;
    *source_size = minimum(shown,
                           maximum(JETKVM_API_REGION_MIN, (int)(end - first)));
    *source_start = minimum((int)first, shown - *source_size);
}

bool jetkvm_api_screen_region(const jetkvm_api_screen_t *screen,
                              const jetkvm_api_region_t *view,
                              jetkvm_api_region_t *source)
{
    if (screen->view_width <= 0 || screen->view_height <= 0 ||
        view->width < 1 || view->height < 1 || view->x < 0 || view->y < 0 ||
        view->x > screen->view_width - view->width ||
        view->y > screen->view_height - view->height) {
        return false;
    }
    source_span(view->x, view->width, screen->view_width, screen->shown_width,
                &source->x, &source->width);
    source_span(view->y, view->height, screen->view_height,
                screen->shown_height, &source->y, &source->height);
    return true;
}

static void view_span(int start, int size, int shown, int view,
                      int *view_start, int *view_size)
{
    const int64_t first = (int64_t)start * view / shown;
    const int64_t end = ((int64_t)(start + size) * view + shown - 1) / shown;
    *view_start = (int)first;
    *view_size = (int)(end - first);
}

void jetkvm_api_screen_view_area(const jetkvm_api_screen_t *screen,
                                 const jetkvm_api_region_t *source,
                                 jetkvm_api_region_t *view)
{
    view_span(source->x, source->width, screen->shown_width,
              screen->view_width, &view->x, &view->width);
    view_span(source->y, source->height, screen->shown_height,
              screen->view_height, &view->y, &view->height);
}

bool jetkvm_api_region_parse(const char *text, jetkvm_api_region_t *region)
{
    int *const fields[] = {
        &region->x, &region->y, &region->width, &region->height,
    };
    const char *cursor = text;
    for (size_t i = 0U; i < ARRAY_SIZE(fields); ++i) {
        while (*cursor == ' ') {
            cursor++;
        }
        char *end = NULL;
        long value = strtol(cursor, &end, 10);
        if (end == cursor || value < -1000000L || value > 1000000L) {
            return false;
        }
        *fields[i] = (int)value;
        cursor = end;
        while (*cursor == ' ') {
            cursor++;
        }
        if (*cursor != (i + 1U < ARRAY_SIZE(fields) ? ',' : '\0')) {
            return false;
        }
        cursor++;
    }
    return true;
}

bool jetkvm_api_screenshot_size_parse(const char *value, bool *full)
{
    if (value == NULL || value[0] == '\0') {
        *full = false;
        return true;
    }
    if (strcmp(value, "full") == 0) {
        *full = true;
        return true;
    }
    return false;
}

bool jetkvm_api_screenshot_quality_parse(const char *value, uint8_t *quality)
{
    if (value == NULL || value[0] == '\0') {
        *quality = 0U;
        return true;
    }
    unsigned parsed = 0U;
    for (const char *cursor = value; *cursor != '\0'; ++cursor) {
        if (*cursor < '0' || *cursor > '9') {
            return false;
        }
        parsed = parsed * 10U + (unsigned)(*cursor - '0');
        if (parsed > 100U) {
            return false;
        }
    }
    if (parsed < 1U) {
        return false;
    }
    *quality = (uint8_t)parsed;
    return true;
}

bool jetkvm_api_wait_mode_parse(const char *value, bool allow_none,
                                jetkvm_api_wait_mode_t *mode)
{
    if (value == NULL || value[0] == '\0') {
        *mode = JETKVM_API_WAIT_NONE;
        return true;
    }
    if (strcmp(value, "change") == 0) {
        *mode = JETKVM_API_WAIT_CHANGE;
        return true;
    }
    if (strcmp(value, "stable") == 0) {
        *mode = JETKVM_API_WAIT_STABLE;
        return true;
    }
    if (allow_none && strcmp(value, "none") == 0) {
        *mode = JETKVM_API_WAIT_NONE;
        return true;
    }
    return false;
}

bool jetkvm_api_uint_range_parse(const char *value, uint32_t min_value,
                                 uint32_t max_value, uint32_t fallback,
                                 uint32_t *out)
{
    if (value == NULL || value[0] == '\0') {
        *out = fallback;
        return true;
    }
    uint64_t parsed = 0U;
    for (const char *cursor = value; *cursor != '\0'; ++cursor) {
        if (*cursor < '0' || *cursor > '9') {
            return false;
        }
        parsed = parsed * 10U + (uint64_t)(*cursor - '0');
        if (parsed > max_value) {
            return false;
        }
    }
    if (parsed < min_value) {
        return false;
    }
    *out = (uint32_t)parsed;
    return true;
}

bool jetkvm_api_threshold_parse(const char *value, uint16_t *permille)
{
    if (value == NULL || value[0] == '\0') {
        *permille = JETKVM_API_WAIT_THRESHOLD_DEFAULT_PERMILLE;
        return true;
    }
    const char *cursor = value;
    if (*cursor < '0' || *cursor > '9') {
        return false;
    }
    uint32_t whole = 0U;
    while (*cursor >= '0' && *cursor <= '9') {
        whole = whole * 10U + (uint32_t)(*cursor - '0');
        if (whole > 100U) {
            return false;
        }
        cursor++;
    }
    uint32_t tenths = 0U;
    bool round_up = false;
    if (*cursor == '.') {
        cursor++;
        if (*cursor < '0' || *cursor > '9') {
            return false;
        }
        size_t frac_index = 0U;
        bool nonzero_frac = false;
        while (*cursor >= '0' && *cursor <= '9') {
            const uint32_t digit = (uint32_t)(*cursor - '0');
            if (digit != 0U) {
                nonzero_frac = true;
            }
            if (frac_index == 0U) {
                tenths = digit;
            } else if (frac_index == 1U) {
                round_up = digit >= 5U;
            }
            frac_index++;
            cursor++;
        }
        if (whole == 100U && nonzero_frac) {
            return false;
        }
    }
    if (*cursor != '\0') {
        return false;
    }
    uint32_t result = whole * 10U + tenths + (round_up ? 1U : 0U);
    if (result > 1000U) {
        result = 1000U;
    }
    *permille = (uint16_t)result;
    return true;
}

bool jetkvm_api_threshold_from_double(double value, uint16_t *permille)
{
    if (!(value >= 0.0 && value <= 100.0)) {
        return false;
    }
    uint32_t scaled = (uint32_t)(value * 10.0 + 0.5);
    if (scaled > 1000U) {
        scaled = 1000U;
    }
    *permille = (uint16_t)scaled;
    return true;
}

static const struct {
    const char *name;
    uint8_t mask;
} s_modifiers[] = {
    { "ctrl", 0x01U }, { "control", 0x01U }, { "shift", 0x02U },
    { "alt", 0x04U }, { "option", 0x04U }, { "altgr", 0x40U },
    { "meta", 0x08U }, { "cmd", 0x08U }, { "command", 0x08U },
    { "win", 0x08U }, { "super", 0x08U },
};

static const struct {
    const char *name;
    const char *code;
} s_keys[] = {
    { "enter", "Enter" }, { "return", "Enter" }, { "esc", "Escape" },
    { "escape", "Escape" }, { "tab", "Tab" }, { "space", "Space" },
    { "backspace", "Backspace" }, { "delete", "Delete" },
    { "del", "Delete" }, { "insert", "Insert" }, { "home", "Home" },
    { "end", "End" }, { "pageup", "PageUp" }, { "pagedown", "PageDown" },
    { "up", "ArrowUp" }, { "down", "ArrowDown" }, { "left", "ArrowLeft" },
    { "right", "ArrowRight" }, { "capslock", "CapsLock" },
    { "printscreen", "PrintScreen" }, { "menu", "ContextMenu" },
    { "-", "Minus" }, { "=", "Equal" }, { "[", "BracketLeft" },
    { "]", "BracketRight" }, { "\\", "Backslash" }, { ";", "Semicolon" },
    { "'", "Quote" }, { ",", "Comma" }, { ".", "Period" }, { "/", "Slash" },
    { "`", "Backquote" },
};

#define KEY_NAME_CAPACITY 32U

static bool all_digits(const char *text)
{
    if (*text == '\0') {
        return false;
    }
    for (; *text != '\0'; ++text) {
        if (*text < '0' || *text > '9') {
            return false;
        }
    }
    return true;
}

static void key_code_name(const char *part, const char *lower,
                          char code[KEY_NAME_CAPACITY])
{
    for (size_t i = 0U; i < ARRAY_SIZE(s_keys); ++i) {
        if (strcmp(s_keys[i].name, lower) == 0) {
            snprintf(code, KEY_NAME_CAPACITY, "%s", s_keys[i].code);
            return;
        }
    }
    if (lower[1] == '\0' && lower[0] >= 'a' && lower[0] <= 'z') {
        snprintf(code, KEY_NAME_CAPACITY, "Key%c", lower[0] - 'a' + 'A');
    } else if (lower[1] == '\0' && lower[0] >= '0' && lower[0] <= '9') {
        snprintf(code, KEY_NAME_CAPACITY, "Digit%c", lower[0]);
    } else if (lower[0] == 'f' && all_digits(lower + 1)) {
        snprintf(code, KEY_NAME_CAPACITY, "F%s", lower + 1);
    } else {
        snprintf(code, KEY_NAME_CAPACITY, "%s", part);
    }
}

bool jetkvm_api_key_combination(const char *combination,
                                jetkvm_api_key_usage_fn key_usage,
                                uint8_t *modifier, uint8_t keys[6],
                                char *reason, size_t reason_capacity)
{
    *modifier = 0U;
    memset(keys, 0, 6U);
    size_t key_count = 0U;
    const char *cursor = combination != NULL ? combination : "";
    for (;;) {
        const char *end = strchr(cursor, '+');
        size_t size = end != NULL ? (size_t)(end - cursor) : strlen(cursor);
        while (size > 0U && is_space(*cursor)) {
            cursor++;
            size--;
        }
        while (size > 0U && is_space(cursor[size - 1U])) {
            size--;
        }
        if (size == 0U) {
            snprintf(reason, reason_capacity,
                     "keys must name a key, for example enter or ctrl+c");
            return false;
        }
        char part[KEY_NAME_CAPACITY];
        char lower[KEY_NAME_CAPACITY];
        if (size >= sizeof(part)) {
            snprintf(reason, reason_capacity, "unknown key: %.40s", cursor);
            return false;
        }
        for (size_t i = 0U; i < size; ++i) {
            part[i] = cursor[i];
            lower[i] = ascii_lower(cursor[i]);
        }
        part[size] = '\0';
        lower[size] = '\0';

        bool is_modifier = false;
        for (size_t i = 0U; i < ARRAY_SIZE(s_modifiers); ++i) {
            if (strcmp(s_modifiers[i].name, lower) == 0) {
                *modifier |= s_modifiers[i].mask;
                is_modifier = true;
                break;
            }
        }
        if (!is_modifier) {
            char code[KEY_NAME_CAPACITY];
            uint8_t usage = 0U;
            key_code_name(part, lower, code);
            if (!key_usage(code, &usage) || usage == 0U) {
                snprintf(reason, reason_capacity, "unknown key: %s", part);
                return false;
            }
            if (key_count == 6U) {
                snprintf(reason, reason_capacity,
                         "a key combination has at most 6 keys");
                return false;
            }
            keys[key_count++] = usage;
        }
        if (end == NULL) {
            return true;
        }
        cursor = end + 1;
    }
}

static size_t utf8_size(uint8_t lead)
{
    return lead < 0x80U ? 1U : lead < 0xe0U ? 2U : lead < 0xf0U ? 3U : 4U;
}

void jetkvm_api_action_text(const char *text, char *output, size_t capacity)
{
    static const char line_end[] = "\xe2\x86\xb5";
    static const char ellipsis[] = "\xe2\x80\xa6";
    const size_t limit = 40U;
    size_t used = 0U;
    size_t characters = 0U;
    if (capacity == 0U) {
        return;
    }
    while (*text != '\0') {
        const size_t source = utf8_size((uint8_t)*text);
        const bool newline = *text == '\n';
        const size_t size = newline ? sizeof(line_end) - 1U : source;
        if (strnlen(text, source) < source) {
            break;
        }
        if (characters == limit) {
            if (used + sizeof(ellipsis) <= capacity) {
                memcpy(output + used, ellipsis, sizeof(ellipsis) - 1U);
                used += sizeof(ellipsis) - 1U;
            }
            break;
        }
        /* Room for this character and a later ellipsis. */
        if (used + size + sizeof(ellipsis) > capacity) {
            break;
        }
        memcpy(output + used, newline ? line_end : text, size);
        used += size;
        characters++;
        text += source;
    }
    output[used] = '\0';
}

#define TERMINAL_ESCAPE_MAX 256U

/* The length of the escape sequence at data[0], or 0 when it has no end
 * yet. */
static size_t escape_length(const uint8_t *data, size_t size)
{
    if (size < 2U) {
        return 0U;
    }
    switch (data[1]) {
    case '[':
        for (size_t i = 2U; i < size; ++i) {
            if (data[i] < 0x20U || data[i] > 0x3fU) {
                return data[i] >= 0x40U && data[i] <= 0x7eU ? i + 1U : i;
            }
        }
        return 0U;
    case ']':
    case 'P':
    case 'X':
    case '^':
    case '_':
        for (size_t i = 2U; i < size; ++i) {
            if (data[i] == 0x07U) {
                return i + 1U;
            }
            if (data[i] == 0x1bU && i + 1U < size && data[i + 1U] == '\\') {
                return i + 2U;
            }
        }
        return 0U;
    default:
        break;
    }
    for (size_t i = 1U; i < size; ++i) {
        if (data[i] < 0x20U || data[i] > 0x2fU) {
            return data[i] >= 0x30U && data[i] <= 0x7eU ? i + 1U : i;
        }
    }
    return 0U;
}

size_t jetkvm_api_terminal_text(const uint8_t *input, size_t size,
                                char *output, size_t capacity,
                                size_t *consumed)
{
    size_t used = 0U;
    size_t i = 0U;
    while (i < size) {
        const uint8_t c = input[i];
        if (c == 0x1bU) {
            size_t length = escape_length(input + i, size - i);
            if (length == 0U) {
                if (size - i <= TERMINAL_ESCAPE_MAX) {
                    break;
                }
                length = 1U;
            }
            i += length;
            continue;
        }
        if (c == '\r') {
            if (i + 1U == size) {
                break;
            }
            if (input[i + 1U] != '\n' && input[i + 1U] != '\r') {
                while (used > 0U && output[used - 1U] != '\n') {
                    used--;
                }
            }
        } else if (c == '\b') {
            if (used > 0U && output[used - 1U] != '\n') {
                used--;
                while (used > 0U && ((uint8_t)output[used] & 0xc0U) == 0x80U) {
                    used--;
                }
            }
        } else if (c == '\n' || c == '\t' || (c >= 0x20U && c != 0x7fU)) {
            if (used + 1U >= capacity) {
                break;
            }
            output[used++] = (char)c;
        }
        i++;
    }
    if (capacity > 0U) {
        output[used] = '\0';
    }
    *consumed = i;
    return used;
}

static size_t stream_append(char *text, size_t capacity, size_t used,
                            const char *format, ...)
{
    if (used >= capacity) {
        return used;
    }
    va_list arguments;
    va_start(arguments, format);
    const int written = vsnprintf(text + used, capacity - used, format,
                                  arguments);
    va_end(arguments);
    if (written < 0) {
        return used;
    }
    return (size_t)written < capacity - used ? used + (size_t)written :
                                               capacity - 1U;
}

/* JSON carries the text: a byte that is not UTF-8 becomes '?'. */
static void replace_invalid_utf8(char *text, size_t size)
{
    size_t i = 0U;
    while (i < size) {
        const uint8_t lead = (uint8_t)text[i];
        size_t length = utf8_size(lead);
        bool valid = lead < 0x80U || (lead >= 0xc2U && lead <= 0xf4U);
        for (size_t k = 1U; valid && k < length; ++k) {
            valid = i + k < size && ((uint8_t)text[i + k] & 0xc0U) == 0x80U;
        }
        if (valid && length > 2U) {
            /* No overlong form, no surrogate, nothing above U+10FFFF. */
            const uint8_t second = (uint8_t)text[i + 1U];
            valid = !(lead == 0xe0U && second < 0xa0U) &&
                    !(lead == 0xedU && second > 0x9fU) &&
                    !(lead == 0xf0U && second < 0x90U) &&
                    !(lead == 0xf4U && second > 0x8fU);
        }
        if (!valid) {
            text[i] = '?';
            length = 1U;
        }
        i += length;
    }
}

static const char *stream_reason(const jetkvm_api_stream_t *stream)
{
    return stream->reason[0] != '\0' ? stream->reason :
                                       "the other side closed it";
}

/* A shell prints in pieces of some hundred bytes. The buffer has room for
 * twice the limit, so one move of the newest part makes room for a whole
 * limit of new output, not for one piece. */
static void stream_keep_newest(jetkvm_api_stream_t *stream)
{
    if (stream->used <= stream->limit) {
        return;
    }
    const size_t over = stream->used - stream->limit;
    memmove(stream->unread, stream->unread + over, stream->limit);
    stream->used = stream->limit;
    stream->held = stream->held > over ? stream->held - over : 0U;
    stream->dropped = true;
}

void jetkvm_api_stream_start(jetkvm_api_stream_t *stream, uint8_t *unread,
                             size_t limit, int64_t now_ms)
{
    memset(stream, 0, sizeof(*stream));
    stream->unread = unread;
    stream->limit = limit;
    stream->last_use_ms = now_ms;
}

void jetkvm_api_stream_write(jetkvm_api_stream_t *stream, const uint8_t *data,
                             size_t length, int64_t now_ms)
{
    if (stream->ended || length == 0U) {
        return;
    }
    if (length > stream->limit) {
        data += length - stream->limit;
        length = stream->limit;
        stream->dropped = true;
    }
    if (stream->used + length > 2U * stream->limit) {
        stream_keep_newest(stream);
    }
    memcpy(stream->unread + stream->used, data, length);
    stream->used += length;
    stream->fresh = true;
    stream->last_output_ms = now_ms;
}

bool jetkvm_api_stream_end(jetkvm_api_stream_t *stream, const char *reason)
{
    if (stream->ended) {
        return false;
    }
    stream->ended = true;
    size_t length = reason ? strnlen(reason, sizeof(stream->reason) - 1U) : 0U;
    while (length > 0U && reason[length - 1U] == '.') {
        length--;
    }
    if (length > 0U) {
        memcpy(stream->reason, reason, length);
    }
    stream->reason[length] = '\0';
    return true;
}

void jetkvm_api_stream_begin(jetkvm_api_stream_t *stream, bool has_input,
                             int64_t now_ms)
{
    stream->last_use_ms = now_ms;
    stream->fresh = !has_input && stream->used > stream->held;
    stream->deadline_ms = now_ms + JETKVM_API_STREAM_MAX_WAIT_MS;
}

int64_t jetkvm_api_stream_wait_ms(const jetkvm_api_stream_t *stream,
                                  int64_t now_ms)
{
    if (stream->ended) {
        return 0;
    }
    int64_t wait = stream->deadline_ms - now_ms;
    if (stream->fresh) {
        const int64_t quiet =
            stream->last_output_ms + JETKVM_API_STREAM_QUIET_MS - now_ms;
        wait = quiet < wait ? quiet : wait;
    }
    return wait > 0 ? wait : 0;
}

/* The bytes at the end of the text that start a UTF-8 character and do not
 * complete it, when they are also the end of the consumed input. */
static size_t cut_character(const uint8_t *input, size_t consumed,
                            const char *text, size_t size)
{
    for (size_t length = 1U; length <= 3U && length <= size; ++length) {
        const uint8_t byte = (uint8_t)text[size - length];
        if ((byte & 0xc0U) == 0x80U) {
            continue;
        }
        const bool cut = byte >= 0xc2U && byte <= 0xf4U &&
                         utf8_size(byte) > length && consumed >= length &&
                         memcmp(input + consumed - length,
                                text + size - length, length) == 0;
        return cut ? length : 0U;
    }
    return 0U;
}

/* The unread output as text at text[used..]; what an escape sequence, a
 * carriage return or a cut character at the end holds back stays unread.
 * A character that the end of the session cuts becomes '?'. */
static size_t stream_text(jetkvm_api_stream_t *stream, char *text,
                          size_t capacity, size_t used)
{
    size_t consumed = 0U;
    size_t size = used < capacity ?
        jetkvm_api_terminal_text(stream->unread, stream->used, text + used,
                                 capacity - used, &consumed) : 0U;
    if (!stream->ended) {
        const size_t cut =
            cut_character(stream->unread, consumed, text + used, size);
        size -= cut;
        consumed -= cut;
        if (cut > 0U) {
            text[used + size] = '\0';
        }
    }
    replace_invalid_utf8(text + used, size);
    memmove(stream->unread, stream->unread + consumed,
            stream->used - consumed);
    stream->used -= consumed;
    stream->held = stream->used;
    return size;
}

#define STREAM_NOTES_BYTES (JETKVM_API_STREAM_REASON_CAPACITY + 64U)

static size_t stream_dropped_notice(jetkvm_api_stream_t *stream, char *text,
                                    size_t capacity, size_t used)
{
    stream->dropped = false;
    return stream_append(text, capacity, used,
                         "[Older output was dropped. This is the newest "
                         "%u KB.]\n", (unsigned)(stream->limit / 1024U));
}

size_t jetkvm_api_stream_take(jetkvm_api_stream_t *stream, int64_t now_ms,
                              char *text, size_t capacity)
{
    size_t used = 0U;
    if (capacity == 0U) {
        return 0U;
    }
    text[0] = '\0';
    stream->last_use_ms = now_ms;
    stream_keep_newest(stream);
    if (stream->dropped) {
        used = stream_dropped_notice(stream, text, capacity, used);
    }
    const size_t room =
        capacity > STREAM_NOTES_BYTES ? capacity - STREAM_NOTES_BYTES : 0U;
    const size_t size = stream_text(stream, text, room, used);
    used += size;
    const bool open_line = size > 0U && text[used - 1U] != '\n';
    if (stream->ended) {
        stream->used = 0U;
        stream->held = 0U;
        stream->reported = true;
        used = stream_append(text, capacity, used,
                             "%s[The session ended: %s. The next call starts "
                             "a new session.]", open_line ? "\n" : "",
                             stream_reason(stream));
    } else if (size == 0U) {
        used = stream_append(text, capacity, used,
                             "No new output. Call again without input to "
                             "wait for more.");
    } else if (stream->fresh && now_ms - stream->last_output_ms <
                                    JETKVM_API_STREAM_QUIET_MS) {
        used = stream_append(text, capacity, used,
                             "%s[More output arrives. Call again without "
                             "input to read it.]", open_line ? "\n" : "");
    }
    return used;
}

size_t jetkvm_api_stream_last_words(jetkvm_api_stream_t *stream, char *text,
                                    size_t capacity)
{
    if (capacity == 0U) {
        return 0U;
    }
    text[0] = '\0';
    stream_keep_newest(stream);
    const size_t notice = stream->dropped ? stream_dropped_notice(
        stream, text, capacity, 0U) : 0U;
    const size_t room =
        capacity > STREAM_NOTES_BYTES ? capacity - STREAM_NOTES_BYTES : 0U;
    const size_t used = notice + stream_text(stream, text, room, notice);
    const bool open_line = used > notice && text[used - 1U] != '\n';
    stream->used = 0U;
    stream->held = 0U;
    stream->reported = true;
    return stream_append(text, capacity, used,
                         "%s[The earlier session ended: %s. This is a new "
                         "session.]\n", open_line ? "\n" : "",
                         stream_reason(stream));
}

bool jetkvm_api_stream_idle(const jetkvm_api_stream_t *stream, int64_t now_ms)
{
    return now_ms - stream->last_use_ms >= JETKVM_API_STREAM_IDLE_MS;
}

void jetkvm_api_caret_text(const char *text, char *output, size_t capacity)
{
    size_t used = 0U;
    if (capacity == 0U) {
        return;
    }
    for (; *text != '\0' && used + 3U <= capacity; ++text) {
        const uint8_t c = (uint8_t)*text;
        if (c < 0x20U && c != '\n') {
            output[used++] = '^';
            output[used++] = (char)(c + 0x40U);
        } else {
            output[used++] = (char)c;
        }
    }
    output[used] = '\0';
}
