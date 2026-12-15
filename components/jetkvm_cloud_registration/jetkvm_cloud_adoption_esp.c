/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_cloud_adoption.h"

#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static jetkvm_cloud_adoption_code_t s_adoption;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

esp_err_t jetkvm_cloud_adoption_start(char *code, size_t code_capacity)
{
    if (code == NULL || code_capacity < JETKVM_CLOUD_ADOPTION_CODE_LENGTH + 1U) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t random[JETKVM_CLOUD_ADOPTION_CODE_BYTES];
    esp_fill_random(random, sizeof(random));
    taskENTER_CRITICAL(&s_lock);
    jetkvm_cloud_adoption_code_start(&s_adoption, random,
                                     esp_timer_get_time(), code);
    taskEXIT_CRITICAL(&s_lock);
    volatile uint8_t *bytes = random;
    for (size_t i = 0U; i < sizeof(random); ++i) {
        bytes[i] = 0U;
    }
    return ESP_OK;
}

bool jetkvm_cloud_adoption_consume(const char *code)
{
    taskENTER_CRITICAL(&s_lock);
    bool consumed = jetkvm_cloud_adoption_code_consume(
        &s_adoption, code, esp_timer_get_time());
    taskEXIT_CRITICAL(&s_lock);
    return consumed;
}
