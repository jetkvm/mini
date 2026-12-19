#pragma once
#include "freertos/FreeRTOS.h"
#ifndef tskNO_AFFINITY
#define tskNO_AFFINITY (-1)
#endif
void vTaskDelay(TickType_t ticks);
