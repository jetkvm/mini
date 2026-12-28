#pragma once
#include <stddef.h>
#include "esp_err.h"

esp_err_t ethernetif_input(void *netif, void *buffer, size_t len, void *l2_buffer);
