/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

/* The shell on the connected computer that the terminal tool of the API
 * uses. Main connects it to OS Services. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Opens a terminal of rows by cols. NULL with *terminal set, or why
     * none opens, as a sentence without its period. The calls below for the
     * terminal can start before open() returns. */
    const char *(*open)(uint32_t rows, uint32_t cols, uint32_t *terminal);
    void (*input)(uint32_t terminal, const uint8_t *data, size_t length);
    void (*close)(uint32_t terminal);
} webrtc_transport_api_terminal_t;

/* Main calls it once, before webrtc_transport_start(). */
void webrtc_transport_set_api_terminal(
    const webrtc_transport_api_terminal_t *terminal);

/* Shell output of a terminal, from the task of its owner; data is only
 * valid for the call. */
void webrtc_transport_api_terminal_output(uint32_t terminal,
                                          const uint8_t *data, size_t length);
/* The terminal ended other than by close(). reason is a line such as "The
 * shell exited", or "" for none. */
void webrtc_transport_api_terminal_ended(uint32_t terminal,
                                         const char *reason);

#ifdef __cplusplus
}
#endif
