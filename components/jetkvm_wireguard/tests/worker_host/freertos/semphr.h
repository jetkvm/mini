#pragma once
#include "../../../../jetkvm_tailscale/tests/settings_host/freertos/semphr.h"
typedef struct { int unused; } StaticSemaphore_t;
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *storage);
