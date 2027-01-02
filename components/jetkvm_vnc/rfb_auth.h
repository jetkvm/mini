#pragma once

#include <stdbool.h>
#include <stdint.h>

#define RFB_CHALLENGE_BYTES 16U
#define RFB_PASSWORD_MAX 8U

void rfb_des_encrypt(const uint8_t key[8], const uint8_t input[8], uint8_t output[8]);
/* The VNC password check: DES with each password byte's bits reversed. */
bool rfb_auth_check(const char *password, const uint8_t challenge[RFB_CHALLENGE_BYTES],
                    const uint8_t response[RFB_CHALLENGE_BYTES]);
/* 1 to RFB_PASSWORD_MAX printable ASCII characters. */
bool rfb_password_valid(const char *password);
