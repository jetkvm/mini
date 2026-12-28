/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "api_server.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "webrtc_api_terminal.h"

#define TERMINAL_ROWS 50U
#define TERMINAL_COLS 200U
#define TERMINAL_WATCH_US 1000000ULL
/* The output that no call read of the session before, and the text of this
 * call. */
#define TERMINAL_TEXT_BYTES (2U * JETKVM_API_STREAM_TEXT_CAPACITY)

static const char TERMINAL_INSTEAD[] =
    "Use the screenshot, type_text and press_key tools.";

/* One session for all tokens, as on the JetKVM. Three tasks use it under
 * `lock`: the API task (calls), the owner of the shell (output and end) and
 * the timer task (the watch). */
static EXT_RAM_BSS_ATTR struct {
    SemaphoreHandle_t lock;
    SemaphoreHandle_t wake;
    esp_timer_handle_t watch;
    webrtc_transport_api_terminal_t host;
    /* A session exists; its shell can have ended. */
    bool exists;
    uint32_t terminal;
    /* The token of the last call. */
    jetkvm_api_identity_t owner;
    uint32_t calls;
    jetkvm_api_stream_t stream;
    uint8_t unread[2U * JETKVM_API_STREAM_UNREAD_BYTES];
} s_terminal;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

void webrtc_transport_set_api_terminal(
    const webrtc_transport_api_terminal_t *terminal)
{
    s_terminal.host = *terminal;
}

void webrtc_transport_api_terminal_output(uint32_t terminal,
                                          const uint8_t *data, size_t length)
{
    xSemaphoreTake(s_terminal.lock, portMAX_DELAY);
    const bool known = s_terminal.exists && s_terminal.terminal == terminal;
    if (known) {
        jetkvm_api_stream_write(&s_terminal.stream, data, length, now_ms());
    }
    xSemaphoreGive(s_terminal.lock);
    if (known) {
        xSemaphoreGive(s_terminal.wake);
    }
}

void webrtc_transport_api_terminal_ended(uint32_t terminal, const char *reason)
{
    xSemaphoreTake(s_terminal.lock, portMAX_DELAY);
    const bool ended = s_terminal.exists && s_terminal.terminal == terminal &&
                       jetkvm_api_stream_end(&s_terminal.stream, reason);
    xSemaphoreGive(s_terminal.lock);
    if (ended) {
        xSemaphoreGive(s_terminal.wake);
    }
}

/* Closes the shell of a token that lost its access, and one that no call
 * used for 10 minutes. */
static void terminal_watch(void *arg)
{
    (void)arg;
    static EXT_RAM_BSS_ATTR jetkvm_api_identity_t owner;
    static EXT_RAM_BSS_ATTR jetkvm_api_error_t refused;
    xSemaphoreTake(s_terminal.lock, portMAX_DELAY);
    const bool live = s_terminal.exists && !s_terminal.stream.ended;
    const uint32_t terminal = s_terminal.terminal;
    const uint32_t calls = s_terminal.calls;
    const bool idle =
        live && jetkvm_api_stream_idle(&s_terminal.stream, now_ms());
    owner = s_terminal.owner;
    if (!live) {
        (void)esp_timer_stop(s_terminal.watch);
    }
    xSemaphoreGive(s_terminal.lock);
    if (!live) {
        return;
    }
    const char *reason = NULL;
    if (!jetkvm_api_access_allowed(&owner, &refused)) {
        reason = refused.message;
    } else if (idle) {
        reason = "no call used it for 10 minutes";
    }
    if (!reason) {
        return;
    }
    /* A call since the first look has a new owner or a new last use: the
     * next watch decides on those. */
    xSemaphoreTake(s_terminal.lock, portMAX_DELAY);
    const bool ended = s_terminal.exists && s_terminal.terminal == terminal &&
                       s_terminal.calls == calls &&
                       jetkvm_api_stream_end(&s_terminal.stream, reason);
    xSemaphoreGive(s_terminal.lock);
    if (ended) {
        s_terminal.host.close(terminal);
        xSemaphoreGive(s_terminal.wake);
    }
}

/* On the API task only. */
static bool terminal_ready(void)
{
    if (s_terminal.watch) {
        return true;
    }
    if (!s_terminal.lock) {
        s_terminal.lock = xSemaphoreCreateMutex();
    }
    if (!s_terminal.wake) {
        s_terminal.wake = xSemaphoreCreateBinary();
    }
    if (!s_terminal.lock || !s_terminal.wake) {
        return false;
    }
    const esp_timer_create_args_t args = {
        .callback = terminal_watch,
        .name = "api_terminal",
    };
    return esp_timer_create(&args, &s_terminal.watch) == ESP_OK;
}

/* The Enter key of a terminal sends a carriage return. Returns the new
 * length. */
static size_t enter_keys(char *text)
{
    size_t used = 0U;
    for (size_t i = 0U; text[i] != '\0'; ++i) {
        if (text[i] == '\r' && text[i + 1U] == '\n') {
            continue;
        }
        text[used++] = text[i] == '\n' ? '\r' : text[i];
    }
    return used;
}

static void report_input(const api_call_t *call, const char *input)
{
    char caret[128];
    char shown[200];
    char action[240];
    jetkvm_api_caret_text(input, caret, sizeof(caret));
    jetkvm_api_action_text(caret, shown, sizeof(shown));
    snprintf(action, sizeof(action), "Ran “%s” in the terminal", shown);
    api_report_activity(call, action, NULL, false, NULL);
}

bool api_terminal_call(const api_call_t *call, const char *input, char **text,
                       char *error, size_t error_capacity)
{
    const bool has_input = input[0] != '\0';
    if (!s_terminal.host.open) {
        snprintf(error, error_capacity,
                 "the terminal needs OS Services on the connected computer, "
                 "and it is not connected. %s", TERMINAL_INSTEAD);
        return false;
    }
    jetkvm_api_error_t refused;
    if (has_input && jetkvm_api_person_has_control()) {
        jetkvm_api_error_person_control(&refused);
        snprintf(error, error_capacity, "%s", refused.message);
        return false;
    }
    char *keys = has_input ? cJSON_malloc(strlen(input) + 1U) : NULL;
    char *out = cJSON_malloc(TERMINAL_TEXT_BYTES);
    if (!terminal_ready() || !out || (has_input && !keys)) {
        cJSON_free(keys);
        cJSON_free(out);
        snprintf(error, error_capacity,
                 "the JetKVM has no memory free for this call");
        return false;
    }
    size_t used = 0U;
    xSemaphoreTake(s_terminal.lock, portMAX_DELAY);
    /* A new call can arrive before the one-second watch closes the old
     * session. Never carry its shell or unread output across a pause. */
    if (s_terminal.exists &&
        s_terminal.owner.mcp_generation != call->identity.mcp_generation) {
        const uint32_t previous = s_terminal.terminal;
        const bool live = !s_terminal.stream.ended;
        s_terminal.exists = false;
        if (live) {
            xSemaphoreGive(s_terminal.lock);
            s_terminal.host.close(previous);
            xSemaphoreTake(s_terminal.lock, portMAX_DELAY);
        }
    }
    if (!jetkvm_api_access_allowed(&call->identity, &refused)) {
        xSemaphoreGive(s_terminal.lock);
        cJSON_free(keys);
        cJSON_free(out);
        snprintf(error, error_capacity, "%s", refused.message);
        return false;
    }
    if (!s_terminal.exists || s_terminal.stream.ended) {
        /* Under the lock: the output of the new shell waits until the
         * session has its terminal. After a refusal, the unread output of
         * the session that ended stays for the call that opens the next. */
        uint32_t terminal = 0U;
        const char *refusal =
            s_terminal.host.open(TERMINAL_ROWS, TERMINAL_COLS, &terminal);
        if (refusal) {
            xSemaphoreGive(s_terminal.lock);
            cJSON_free(keys);
            cJSON_free(out);
            snprintf(error, error_capacity, "%s. %s", refusal,
                     TERMINAL_INSTEAD);
            return false;
        }
        if (s_terminal.exists && !s_terminal.stream.reported) {
            used = jetkvm_api_stream_last_words(&s_terminal.stream, out,
                                                TERMINAL_TEXT_BYTES);
        }
        jetkvm_api_stream_start(&s_terminal.stream, s_terminal.unread,
                                JETKVM_API_STREAM_UNREAD_BYTES, now_ms());
        s_terminal.terminal = terminal;
        s_terminal.exists = true;
        if (!esp_timer_is_active(s_terminal.watch)) {
            (void)esp_timer_start_periodic(s_terminal.watch,
                                           TERMINAL_WATCH_US);
        }
    }
    s_terminal.owner = call->identity;
    s_terminal.calls++;
    jetkvm_api_stream_begin(&s_terminal.stream, has_input, now_ms());
    const uint32_t terminal = s_terminal.terminal;
    xSemaphoreGive(s_terminal.lock);

    if (has_input) {
        if (!jetkvm_api_access_allowed(&call->identity, &refused)) {
            cJSON_free(keys);
            cJSON_free(out);
            snprintf(error, error_capacity, "%s", refused.message);
            return false;
        }
        report_input(call, input);
        strcpy(keys, input);
        const size_t length = enter_keys(keys);
        s_terminal.host.input(terminal, (const uint8_t *)keys, length);
        cJSON_free(keys);
    }
    for (;;) {
        xSemaphoreTake(s_terminal.lock, portMAX_DELAY);
        const int64_t now = now_ms();
        const int64_t wait = jetkvm_api_stream_wait_ms(&s_terminal.stream, now);
        if (wait == 0) {
            used += jetkvm_api_stream_take(&s_terminal.stream, now, out + used,
                                           TERMINAL_TEXT_BYTES - used);
        }
        xSemaphoreGive(s_terminal.lock);
        if (wait == 0) {
            break;
        }
        (void)xSemaphoreTake(s_terminal.wake, pdMS_TO_TICKS(wait) + 1U);
    }
    *text = out;
    return true;
}
