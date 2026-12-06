/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

/*
 * The pointer type: what the target computer gets from the page's absolute
 * positions. It is in NVS with the other device settings (namespace
 * jkvm_settings), so a factory reset erases it. Without a stored value it is
 * the absolute mouse.
 *
 * Reads the setting for the first enumeration and registers the
 * getPointerType and setPointerType RPCs. Call once, after NVS is ready and
 * before jetkvm_usb_service_start().
 */
void jetkvm_pointer_start(void);
