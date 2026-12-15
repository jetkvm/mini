/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JETKVM_CLOUD_ADOPTION_CODE_BYTES 32U
#define JETKVM_CLOUD_ADOPTION_CODE_LENGTH (2U * JETKVM_CLOUD_ADOPTION_CODE_BYTES)
#define JETKVM_CLOUD_ADOPTION_CODE_LIFETIME_US (10LL * 60LL * 1000000LL)

typedef struct {
    char code[JETKVM_CLOUD_ADOPTION_CODE_LENGTH + 1U];
    int64_t expires_us;
} jetkvm_cloud_adoption_code_t;

void jetkvm_cloud_adoption_code_start(
    jetkvm_cloud_adoption_code_t *adoption,
    const uint8_t random[JETKVM_CLOUD_ADOPTION_CODE_BYTES], int64_t now_us,
    char code[JETKVM_CLOUD_ADOPTION_CODE_LENGTH + 1U]);

bool jetkvm_cloud_adoption_code_consume(
    jetkvm_cloud_adoption_code_t *adoption, const char *code, int64_t now_us);

esp_err_t jetkvm_cloud_adoption_start(char *code, size_t code_capacity);

bool jetkvm_cloud_adoption_consume(const char *code);

#ifdef __cplusplus
}
#endif
