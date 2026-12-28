/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "jetkvm_api_core.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t jetkvm_api_init(void);

/* Called on the task that changes API access, MCP or person control. */
typedef void (*jetkvm_api_state_listener_t)(bool enabled, bool mcp_enabled,
                                            bool person_control);
void jetkvm_api_set_state_listener(jetkvm_api_state_listener_t listener);

void jetkvm_api_get_state(jetkvm_api_tokens_t *tokens, bool *mcp_enabled,
                          bool *person_control);
bool jetkvm_api_enabled(void);

/* The four calls below write flash: call them on a task with a stack in
 * internal RAM. They return NULL, or the reason for a refusal. */
const char *jetkvm_api_set_enabled(bool enabled);
const char *jetkvm_api_set_mcp_enabled(bool enabled);
const char *jetkvm_api_create_token(
    const char *name, const char *role, const char *client,
    int expires_in_days, char id[JETKVM_API_TOKEN_ID_CAPACITY],
    char secret[JETKVM_API_TOKEN_SECRET_CAPACITY]);
const char *jetkvm_api_revoke_token(const char *id);

/* A person in the web UI session `session` takes control (held) or gives it
 * back. While a person has control no token sends input. false when the
 * session is 0. */
bool jetkvm_api_set_person_control(uint32_t session, bool held);
/* The control of a person ends with the session that took it. */
void jetkvm_api_session_ended(uint32_t session);
bool jetkvm_api_person_has_control(void);

/* A person used the keyboard or mouse in the web UI. Never blocks. */
void jetkvm_api_note_person_input(bool extends_only);

/* The token of an Authorization header value. false with the error when the
 * request is refused. It can write flash (the time of the last use, once an
 * hour): call it on a task with a stack in internal RAM. */
bool jetkvm_api_authenticate(const char *authorization, bool via_mcp,
                             jetkvm_api_identity_t *identity,
                             jetkvm_api_error_t *error);

/* The token still has access: a long call checks again before each step. */
bool jetkvm_api_access_allowed(const jetkvm_api_identity_t *identity,
                               jetkvm_api_error_t *error);
/* The token has access and no person uses or holds the keyboard and
 * mouse. */
bool jetkvm_api_input_allowed(const jetkvm_api_identity_t *identity,
                              jetkvm_api_error_t *error);

#ifdef __cplusplus
}
#endif
