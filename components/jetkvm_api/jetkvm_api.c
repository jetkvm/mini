/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_api.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "jetkvm_time_sync.h"
#include "nvs.h"
#include "psa/crypto.h"

#define API_NAMESPACE "jk_api"
#define API_KEY "access"
/* A separate NVS key keeps the size and CRC of existing token records. */
#define MCP_PAUSED_KEY "mcp_paused"
#define API_MAGIC 0x49504b4aU
#define API_VERSION 1U

typedef struct {
    uint32_t magic;
    uint32_t version;
    jetkvm_api_tokens_t tokens;
    uint32_t crc32;
} api_record_t;

static const char *TAG = "jetkvm_api";

static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;
static EXT_RAM_BSS_ATTR jetkvm_api_tokens_t s_tokens;
static bool s_mcp_paused;
/* Calls already in the queue must stay invalid across a quick off/on. */
static uint32_t s_mcp_generation;
/* The last use that flash holds, by token index. */
static EXT_RAM_BSS_ATTR int64_t s_saved_last_used[JETKVM_API_TOKEN_MAX];
static jetkvm_api_state_listener_t s_listener;

static portMUX_TYPE s_person_lock = portMUX_INITIALIZER_UNLOCKED;
static jetkvm_api_person_input_t s_person_input;
static uint32_t s_person_control_session;

static uint32_t crc32(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0U; i < size; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0U; bit < 8U; ++bit) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1U) ^ (0xedb88320U & mask);
        }
    }
    return ~crc;
}

/* Call with s_lock held. */
static esp_err_t save(const jetkvm_api_tokens_t *tokens)
{
    api_record_t *record = calloc(1U, sizeof(*record));
    if (record == NULL) {
        return ESP_ERR_NO_MEM;
    }
    record->magic = API_MAGIC;
    record->version = API_VERSION;
    record->tokens = *tokens;
    record->crc32 = crc32(record, offsetof(api_record_t, crc32));
    nvs_handle_t handle = 0;
    esp_err_t error = nvs_open(API_NAMESPACE, NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        error = nvs_set_blob(handle, API_KEY, record, sizeof(*record));
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    memset(record, 0, sizeof(*record));
    free(record);
    return error;
}

static esp_err_t load(void)
{
    api_record_t *record = calloc(1U, sizeof(*record));
    if (record == NULL) {
        return ESP_ERR_NO_MEM;
    }
    nvs_handle_t handle = 0;
    esp_err_t opened = nvs_open(API_NAMESPACE, NVS_READONLY, &handle);
    if (opened != ESP_OK) {
        free(record);
        return opened == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : opened;
    }
    uint8_t paused = 0U;
    esp_err_t read = nvs_get_u8(handle, MCP_PAUSED_KEY, &paused);
    if (read != ESP_OK && read != ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        free(record);
        return read;
    }
    s_mcp_paused = paused != 0U;
    size_t size = sizeof(*record);
    esp_err_t error = nvs_get_blob(handle, API_KEY, record, &size);
    nvs_close(handle);
    if (error == ESP_OK && size == sizeof(*record) &&
        record->magic == API_MAGIC && record->version == API_VERSION &&
        record->crc32 == crc32(record, offsetof(api_record_t, crc32)) &&
        jetkvm_api_tokens_valid(&record->tokens)) {
        s_tokens = record->tokens;
        for (size_t i = 0U; i < s_tokens.count; ++i) {
            s_saved_last_used[i] = s_tokens.tokens[i].last_used_at;
        }
    } else if (error == ESP_OK || error == ESP_ERR_NVS_INVALID_LENGTH) {
        ESP_LOGW(TAG, "stored API access is not valid; API access is off");
        error = ESP_OK;
    } else if (error == ESP_ERR_NVS_NOT_FOUND) {
        error = ESP_OK;
    }
    memset(record, 0, sizeof(*record));
    free(record);
    return error;
}

esp_err_t jetkvm_api_init(void)
{
    if (s_lock != NULL) {
        return ESP_OK;
    }
    if (psa_crypto_init() != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    esp_err_t error = load();
    if (error != ESP_OK) {
        return error;
    }
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
    return ESP_OK;
}

void jetkvm_api_set_state_listener(jetkvm_api_state_listener_t listener)
{
    s_listener = listener;
}

bool jetkvm_api_person_has_control(void)
{
    portENTER_CRITICAL(&s_person_lock);
    bool held = s_person_control_session != 0U;
    portEXIT_CRITICAL(&s_person_lock);
    return held;
}

bool jetkvm_api_enabled(void)
{
    if (s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool enabled = s_tokens.enabled;
    xSemaphoreGive(s_lock);
    return enabled;
}

static void announce(void)
{
    jetkvm_api_state_listener_t listener = s_listener;
    if (listener != NULL && s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const bool enabled = s_tokens.enabled;
        const bool mcp_enabled = enabled && !s_mcp_paused;
        xSemaphoreGive(s_lock);
        listener(enabled, mcp_enabled, jetkvm_api_person_has_control());
    }
}

void jetkvm_api_get_state(jetkvm_api_tokens_t *tokens, bool *mcp_enabled,
                          bool *person_control)
{
    memset(tokens, 0, sizeof(*tokens));
    *mcp_enabled = false;
    *person_control = jetkvm_api_person_has_control();
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *tokens = s_tokens;
    *mcp_enabled = s_tokens.enabled && !s_mcp_paused;
    xSemaphoreGive(s_lock);
}

const char *jetkvm_api_set_enabled(bool enabled)
{
    if (s_lock == NULL) {
        return "API access is not available";
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool previous = s_tokens.enabled;
    s_tokens.enabled = enabled;
    esp_err_t error = previous == enabled ? ESP_OK : save(&s_tokens);
    if (error != ESP_OK) {
        s_tokens.enabled = previous;
    } else if (previous && !enabled) {
        s_mcp_generation++;
    }
    xSemaphoreGive(s_lock);
    if (error != ESP_OK) {
        return "failed to save API access state";
    }
    ESP_LOGI(TAG, "API access %s", enabled ? "on" : "off");
    announce();
    return NULL;
}

const char *jetkvm_api_set_mcp_enabled(bool enabled)
{
    if (s_lock == NULL) {
        return "API access is not available";
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_tokens.enabled) {
        xSemaphoreGive(s_lock);
        return "Turn on API access in the JetKVM settings first";
    }
    const bool paused = !enabled;
    if (s_mcp_paused == paused) {
        xSemaphoreGive(s_lock);
        return NULL;
    }
    nvs_handle_t handle = 0;
    esp_err_t error = nvs_open(API_NAMESPACE, NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        error = nvs_set_u8(handle, MCP_PAUSED_KEY, paused ? 1U : 0U);
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (error == ESP_OK) {
        s_mcp_paused = paused;
        if (paused) {
            s_mcp_generation++;
        }
    }
    xSemaphoreGive(s_lock);
    if (error != ESP_OK) {
        return "failed to save MCP access state";
    }
    ESP_LOGI(TAG, "MCP access %s", enabled ? "on" : "off");
    announce();
    return NULL;
}

static bool sha256(const char *text, size_t size,
                   uint8_t hash[JETKVM_API_HASH_BYTES])
{
    size_t written = 0U;
    return psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)text, size,
                            hash, JETKVM_API_HASH_BYTES,
                            &written) == PSA_SUCCESS &&
           written == JETKVM_API_HASH_BYTES;
}

const char *jetkvm_api_create_token(
    const char *name, const char *role, const char *client,
    int expires_in_days, char id[JETKVM_API_TOKEN_ID_CAPACITY],
    char secret[JETKVM_API_TOKEN_SECRET_CAPACITY])
{
    if (s_lock == NULL) {
        return "API access is not available";
    }
    uint8_t id_bytes[JETKVM_API_TOKEN_ID_BYTES];
    uint8_t secret_bytes[JETKVM_API_TOKEN_SECRET_BYTES];
    uint8_t hash[JETKVM_API_HASH_BYTES];
    esp_fill_random(id_bytes, sizeof(id_bytes));
    esp_fill_random(secret_bytes, sizeof(secret_bytes));
    jetkvm_api_secret_text(secret_bytes, secret);
    memset(secret_bytes, 0, sizeof(secret_bytes));
    if (!sha256(secret, strlen(secret), hash)) {
        memset(secret, 0, JETKVM_API_TOKEN_SECRET_CAPACITY);
        return "the token could not be made";
    }

    const char *refusal = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    refusal = jetkvm_api_tokens_add(&s_tokens, name, role, client,
                                    expires_in_days, jetkvm_time_sync_ready(),
                                    (int64_t)time(NULL), id_bytes, hash);
    if (refusal == NULL) {
        const size_t index = s_tokens.count - 1U;
        if (save(&s_tokens) == ESP_OK) {
            s_saved_last_used[index] = 0;
            memcpy(id, s_tokens.tokens[index].id,
                   JETKVM_API_TOKEN_ID_CAPACITY);
            ESP_LOGI(TAG, "API token created: role %s", role);
        } else {
            memset(&s_tokens.tokens[index], 0, sizeof(s_tokens.tokens[0]));
            s_tokens.count--;
            refusal = "failed to save API tokens";
        }
    }
    xSemaphoreGive(s_lock);
    if (refusal != NULL) {
        memset(secret, 0, JETKVM_API_TOKEN_SECRET_CAPACITY);
    }
    return refusal;
}

const char *jetkvm_api_revoke_token(const char *id)
{
    if (s_lock == NULL) {
        return "API access is not available";
    }
    const char *refusal = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    jetkvm_api_tokens_t *next = calloc(1U, sizeof(*next));
    const int index = jetkvm_api_tokens_find_id(&s_tokens, id);
    if (next == NULL) {
        refusal = "out of memory";
    } else if (index < 0) {
        refusal = "unknown token";
    } else {
        *next = s_tokens;
        (void)jetkvm_api_tokens_remove(next, id);
        if (save(next) == ESP_OK) {
            s_tokens = *next;
            memmove(&s_saved_last_used[index], &s_saved_last_used[index + 1],
                    (JETKVM_API_TOKEN_MAX - (size_t)index - 1U) *
                        sizeof(s_saved_last_used[0]));
            s_saved_last_used[JETKVM_API_TOKEN_MAX - 1U] = 0;
            ESP_LOGI(TAG, "API token revoked");
        } else {
            refusal = "failed to save API tokens";
        }
    }
    if (next != NULL) {
        memset(next, 0, sizeof(*next));
        free(next);
    }
    xSemaphoreGive(s_lock);
    return refusal;
}

bool jetkvm_api_set_person_control(uint32_t session, bool held)
{
    if (session == 0U) {
        return false;
    }
    portENTER_CRITICAL(&s_person_lock);
    s_person_control_session = held ? session : 0U;
    portEXIT_CRITICAL(&s_person_lock);
    ESP_LOGI(TAG, "person control %s", held ? "taken" : "given back");
    announce();
    return true;
}

void jetkvm_api_session_ended(uint32_t session)
{
    portENTER_CRITICAL(&s_person_lock);
    const bool held = session != 0U && s_person_control_session == session;
    if (held) {
        s_person_control_session = 0U;
    }
    portEXIT_CRITICAL(&s_person_lock);
}

void jetkvm_api_note_person_input(bool extends_only)
{
    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_person_lock);
    jetkvm_api_person_input_note(&s_person_input, extends_only, now_us);
    portEXIT_CRITICAL(&s_person_lock);
}

static void copy_identity(const jetkvm_api_token_t *token, bool via_mcp,
                          jetkvm_api_identity_t *identity)
{
    memset(identity, 0, sizeof(*identity));
    memcpy(identity->id, token->id, sizeof(identity->id));
    memcpy(identity->name, token->name, sizeof(identity->name));
    memcpy(identity->client, token->client, sizeof(identity->client));
    identity->role = (jetkvm_api_role_t)token->role;
    identity->via_mcp = via_mcp;
    identity->mcp_generation = s_mcp_generation;
}

bool jetkvm_api_authenticate(const char *authorization, bool via_mcp,
                             jetkvm_api_identity_t *identity,
                             jetkvm_api_error_t *error)
{
    memset(error, 0, sizeof(*error));
    if (s_lock == NULL) {
        jetkvm_api_error_disabled(error);
        return false;
    }
    const char *secret = NULL;
    size_t secret_size = 0U;
    uint8_t hash[JETKVM_API_HASH_BYTES] = { 0 };
    const bool bearer =
        jetkvm_api_bearer_secret(authorization, &secret, &secret_size);
    const bool hashed = bearer && sha256(secret, secret_size, hash);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool clock_ready = jetkvm_time_sync_ready();
    const int64_t now = (int64_t)time(NULL);
    const int index = hashed ?
        jetkvm_api_tokens_find_hash(&s_tokens, hash) : -1;
    if (!s_tokens.enabled) {
        jetkvm_api_error_disabled(error);
    } else if (!bearer) {
        jetkvm_api_error_no_bearer(error);
    } else if (index < 0) {
        jetkvm_api_error_revoked(error);
    } else if (!jetkvm_api_token_expired(&s_tokens.tokens[index], clock_ready,
                                         now, error)) {
        jetkvm_api_token_t *token = &s_tokens.tokens[index];
        copy_identity(token, via_mcp, identity);
        const bool refused = jetkvm_api_mcp_refused(
            identity, s_mcp_paused, s_mcp_generation, error);
        if (!refused && clock_ready) {
            token->last_used_at = now;
            if (s_saved_last_used[index] == 0 ||
                now - s_saved_last_used[index] >=
                    JETKVM_API_LAST_USED_SAVE_SECONDS) {
                if (save(&s_tokens) == ESP_OK) {
                    s_saved_last_used[index] = now;
                } else {
                    ESP_LOGW(TAG, "failed to save the last use of a token");
                }
            }
        }
    }
    xSemaphoreGive(s_lock);
    return error->status == 0;
}

static bool check_access(const jetkvm_api_identity_t *identity, bool input,
                         jetkvm_api_error_t *error)
{
    memset(error, 0, sizeof(*error));
    if (s_lock == NULL) {
        jetkvm_api_error_disabled(error);
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool clock_ready = jetkvm_time_sync_ready();
    const int64_t now = (int64_t)time(NULL);
    const int index = jetkvm_api_tokens_find_id(&s_tokens, identity->id);
    if (!s_tokens.enabled) {
        jetkvm_api_error_disabled(error);
    } else if (index < 0) {
        jetkvm_api_error_revoked(error);
    } else if (!jetkvm_api_mcp_refused(identity, s_mcp_paused,
                                      s_mcp_generation, error) &&
               !jetkvm_api_token_expired(&s_tokens.tokens[index], clock_ready,
                                         now, error) && input) {
        const int64_t now_us = esp_timer_get_time();
        portENTER_CRITICAL(&s_person_lock);
        const bool control = s_person_control_session != 0U;
        const bool using =
            jetkvm_api_person_input_holds(&s_person_input, now_us);
        portEXIT_CRITICAL(&s_person_lock);
        if (control) {
            jetkvm_api_error_person_control(error);
        } else if (using) {
            jetkvm_api_error_person_input(error);
        }
    }
    xSemaphoreGive(s_lock);
    return error->status == 0;
}

bool jetkvm_api_access_allowed(const jetkvm_api_identity_t *identity,
                               jetkvm_api_error_t *error)
{
    return check_access(identity, false, error);
}

bool jetkvm_api_input_allowed(const jetkvm_api_identity_t *identity,
                              jetkvm_api_error_t *error)
{
    return check_access(identity, true, error);
}
