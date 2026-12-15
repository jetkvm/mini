/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_cloud_adoption.h"

#include <string.h>

static void forget(jetkvm_cloud_adoption_code_t *adoption)
{
    volatile char *bytes = adoption->code;
    for (size_t i = 0U; i < sizeof(adoption->code); ++i) {
        bytes[i] = '\0';
    }
    adoption->expires_us = 0;
}

void jetkvm_cloud_adoption_code_start(
    jetkvm_cloud_adoption_code_t *adoption,
    const uint8_t random[JETKVM_CLOUD_ADOPTION_CODE_BYTES], int64_t now_us,
    char code[JETKVM_CLOUD_ADOPTION_CODE_LENGTH + 1U])
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0U; i < JETKVM_CLOUD_ADOPTION_CODE_BYTES; ++i) {
        adoption->code[2U * i] = digits[random[i] >> 4U];
        adoption->code[2U * i + 1U] = digits[random[i] & 0x0fU];
    }
    adoption->code[JETKVM_CLOUD_ADOPTION_CODE_LENGTH] = '\0';
    adoption->expires_us = now_us + JETKVM_CLOUD_ADOPTION_CODE_LIFETIME_US;
    memcpy(code, adoption->code, sizeof(adoption->code));
}

bool jetkvm_cloud_adoption_code_consume(
    jetkvm_cloud_adoption_code_t *adoption, const char *code, int64_t now_us)
{
    if (adoption->code[0] == '\0' || code == NULL || code[0] == '\0') {
        return false;
    }
    if (now_us >= adoption->expires_us) {
        forget(adoption);
        return false;
    }
    size_t length = 0U;
    while (length <= JETKVM_CLOUD_ADOPTION_CODE_LENGTH && code[length] != '\0') {
        ++length;
    }
    if (length != JETKVM_CLOUD_ADOPTION_CODE_LENGTH) {
        return false;
    }
    unsigned char difference = 0U;
    for (size_t i = 0U; i < JETKVM_CLOUD_ADOPTION_CODE_LENGTH; ++i) {
        difference |= (unsigned char)(code[i] ^ adoption->code[i]);
    }
    if (difference != 0U) {
        return false;
    }
    forget(adoption);
    return true;
}
