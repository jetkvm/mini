/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

/* The windows and controls on the screen that the MCP results list. Main
 * connects it to OS Services. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The elements on a picture of picture_width x picture_height pixels, in
 * area (x, y, width, height; four zeros: all of it). kvm_display: the
 * picture is from the HDMI capture. NULL when nothing describes the
 * screen; else a text that the caller frees with heap_caps_free(). */
typedef char *(*webrtc_transport_screen_elements_t)(uint16_t picture_width,
                                                     uint16_t picture_height,
                                                     const uint16_t area[4],
                                                     bool kvm_display);

/* Main calls it once, before webrtc_transport_start(). */
void webrtc_transport_set_screen_elements(
    webrtc_transport_screen_elements_t elements);

#ifdef __cplusplus
}
#endif
