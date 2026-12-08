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

#define JETKVM_API_TOKEN_MAX 16U
#define JETKVM_API_TOKEN_NAME_MAX 64U
#define JETKVM_API_TOKEN_NAME_CAPACITY (JETKVM_API_TOKEN_NAME_MAX + 1U)
#define JETKVM_API_TOKEN_ID_CAPACITY 17U
#define JETKVM_API_TOKEN_ID_BYTES 8U
#define JETKVM_API_TOKEN_SECRET_BYTES 24U
/* "jk_", 48 hexadecimal digits and a NUL. */
#define JETKVM_API_TOKEN_SECRET_CAPACITY 52U
#define JETKVM_API_HASH_BYTES 32U
#define JETKVM_API_TOKEN_MAX_EXPIRY_DAYS 3650
#define JETKVM_API_LAST_USED_SAVE_SECONDS 3600
#define JETKVM_API_PERSON_INPUT_HOLD_US (5 * 1000000LL)
#define JETKVM_API_TIME_CAPACITY 21U
#define JETKVM_API_ABS_MOUSE_MAX 32767

#define JETKVM_API_ERROR_UNAUTHORIZED (-32001)
#define JETKVM_API_ERROR_FORBIDDEN (-32002)
#define JETKVM_API_ERROR_DISABLED (-32004)
#define JETKVM_API_ERROR_PERSON_INPUT (-32005)

typedef enum {
    JETKVM_API_ROLE_NONE = 0,
    JETKVM_API_ROLE_VIEW,
    JETKVM_API_ROLE_CONTROL,
    JETKVM_API_ROLE_ADMIN,
    /* A method of the web UI only: no token role allows it. */
    JETKVM_API_ROLE_WEB_UI,
} jetkvm_api_role_t;

typedef struct {
    char id[JETKVM_API_TOKEN_ID_CAPACITY];
    char name[JETKVM_API_TOKEN_NAME_CAPACITY];
    char client[JETKVM_API_TOKEN_NAME_CAPACITY];
    uint8_t role;
    uint8_t hash[JETKVM_API_HASH_BYTES];
    /* Unix seconds; 0 means never used. */
    int64_t last_used_at;
    /* Unix seconds; 0 means no expiry. */
    int64_t expires_at;
} jetkvm_api_token_t;

typedef struct {
    bool enabled;
    uint8_t count;
    jetkvm_api_token_t tokens[JETKVM_API_TOKEN_MAX];
} jetkvm_api_tokens_t;

/* The token of one request. */
typedef struct {
    char id[JETKVM_API_TOKEN_ID_CAPACITY];
    char name[JETKVM_API_TOKEN_NAME_CAPACITY];
    char client[JETKVM_API_TOKEN_NAME_CAPACITY];
    jetkvm_api_role_t role;
} jetkvm_api_identity_t;

typedef struct {
    /* HTTP status; 0 means no error. */
    int status;
    int code;
    char message[320];
} jetkvm_api_error_t;

jetkvm_api_role_t jetkvm_api_role_parse(const char *name);
const char *jetkvm_api_role_name(jetkvm_api_role_t role);
bool jetkvm_api_role_allows(jetkvm_api_role_t role, jetkvm_api_role_t need);

/* The role a JSON-RPC method needs. A method that this table does not name
 * needs the Admin role. */
jetkvm_api_role_t jetkvm_api_method_role(const char *method);
/* The method sends keyboard or mouse input, so a person has priority. */
bool jetkvm_api_method_is_input(const char *method);

void jetkvm_api_hex(const uint8_t *bytes, size_t size, char *output);
/* "jk_" and the secret bytes as hexadecimal digits. */
void jetkvm_api_secret_text(
    const uint8_t secret[JETKVM_API_TOKEN_SECRET_BYTES],
    char output[JETKVM_API_TOKEN_SECRET_CAPACITY]);

/* The secret of an "Authorization: Bearer <secret>" header value, without
 * the spaces around it. false when the header has another form. */
bool jetkvm_api_bearer_secret(const char *authorization, const char **secret,
                              size_t *length);

/* ISO 8601 in UTC, as the web UI reads lastUsedAt and expiresAt. */
void jetkvm_api_time_text(int64_t unix_seconds,
                          char output[JETKVM_API_TIME_CAPACITY]);

bool jetkvm_api_tokens_valid(const jetkvm_api_tokens_t *tokens);

/* Add a token. The name loses the spaces around it. Returns NULL, or the
 * reason for a refusal as a sentence for the person. */
const char *jetkvm_api_tokens_add(
    jetkvm_api_tokens_t *tokens, const char *name, const char *role,
    const char *client, int expires_in_days, bool clock_ready, int64_t now,
    const uint8_t id[JETKVM_API_TOKEN_ID_BYTES],
    const uint8_t hash[JETKVM_API_HASH_BYTES]);

/* false when no token has the ID. */
bool jetkvm_api_tokens_remove(jetkvm_api_tokens_t *tokens, const char *id);

int jetkvm_api_tokens_find_id(const jetkvm_api_tokens_t *tokens,
                              const char *id);

/* The index of the token with this hash, or -1. The time does not depend on
 * which token matches. */
int jetkvm_api_tokens_find_hash(const jetkvm_api_tokens_t *tokens,
                                const uint8_t hash[JETKVM_API_HASH_BYTES]);

void jetkvm_api_error_disabled(jetkvm_api_error_t *error);
void jetkvm_api_error_no_bearer(jetkvm_api_error_t *error);
void jetkvm_api_error_revoked(jetkvm_api_error_t *error);
void jetkvm_api_error_person_control(jetkvm_api_error_t *error);
void jetkvm_api_error_person_input(jetkvm_api_error_t *error);

/* true, with the error, when the token cannot be used now. A token with an
 * expiry needs the time: without it the token is refused. */
bool jetkvm_api_token_expired(const jetkvm_api_token_t *token,
                              bool clock_ready, int64_t now,
                              jetkvm_api_error_t *error);

/* true, with the error, when the role does not allow the method. */
bool jetkvm_api_method_refused(const jetkvm_api_identity_t *identity,
                               const char *method,
                               jetkvm_api_error_t *error);

/* The time of the last keyboard or mouse use of a person. A token sends no
 * input for JETKVM_API_PERSON_INPUT_HOLD_US after it. */
typedef struct {
    bool seen;
    int64_t last_us;
} jetkvm_api_person_input_t;

/* A mouse move without a button, or the keepalive of a held key, only makes
 * a running hold longer: a mouse that the desk moves must not stop a
 * token. */
void jetkvm_api_person_input_note(jetkvm_api_person_input_t *input,
                                  bool extends_only, int64_t now_us);
bool jetkvm_api_person_input_holds(const jetkvm_api_person_input_t *input,
                                   int64_t now_us);

/* The source picture, the part of it from its top left corner that the
 * whole-screen screenshot shows, and that screenshot, in pixels. */
typedef struct {
    int source_width;
    int source_height;
    int shown_width;
    int shown_height;
    int view_width;
    int view_height;
} jetkvm_api_screen_t;

typedef struct {
    int hid_x;
    int hid_y;
    int screen_x;
    int screen_y;
    /* Position in the picture, 0 to 1, as millionths. */
    int pointer_x_ppm;
    int pointer_y_ppm;
} jetkvm_api_point_t;

/* A screenshot pixel as the center of its area in the absolute mouse range
 * and on the source screen. false when it is outside the screenshot. */
bool jetkvm_api_screen_point(const jetkvm_api_screen_t *screen, int x, int y,
                             jetkvm_api_point_t *point);

typedef struct {
    int x;
    int y;
    int width;
    int height;
} jetkvm_api_region_t;

#define JETKVM_API_REGION_MIN 32

/* A region of the screenshot as a region of the source picture, at least
 * JETKVM_API_REGION_MIN pixels on each side. false when it is not inside the
 * screenshot. */
bool jetkvm_api_screen_region(const jetkvm_api_screen_t *screen,
                              const jetkvm_api_region_t *view,
                              jetkvm_api_region_t *source);

/* "x,y,width,height" as four integers. */
bool jetkvm_api_region_parse(const char *text, jetkvm_api_region_t *region);

/* A key combination such as "ctrl+alt+delete" as a modifier byte and up to
 * six keys. key_usage gives the USB usage of a web key code name such as
 * "KeyA". false, with the reason as a sentence, when it names no such
 * combination. */
typedef bool (*jetkvm_api_key_usage_fn)(const char *name, uint8_t *usage);
bool jetkvm_api_key_combination(const char *combination,
                                jetkvm_api_key_usage_fn key_usage,
                                uint8_t *modifier, uint8_t keys[6],
                                char *reason, size_t reason_capacity);

/* The start of a text for the activity line of the web UI: at most 40
 * characters, then an ellipsis; a line end shows as a return symbol. */
void jetkvm_api_action_text(const char *text, char *output, size_t capacity);

/* Terminal output as plain text: escape sequences are removed, a carriage
 * return restarts its line and a backspace removes a character. Writes the
 * text with a NUL and returns its length. *consumed is the input that the
 * text covers: an escape sequence or a carriage return that the end of the
 * input cuts stays for the next call. */
size_t jetkvm_api_terminal_text(const uint8_t *input, size_t size,
                                char *output, size_t capacity,
                                size_t *consumed);

#ifdef __cplusplus
}
#endif
