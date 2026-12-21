#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "jetkvm_control.h"

esp_err_t jetkvm_wireguard_init(void);
void jetkvm_wireguard_fill_control_context(jetkvm_wireguard_context_t *context);
/* The device's address in the VPN while the tunnel exists. */
bool jetkvm_wireguard_address(uint8_t ipv4[4]);
