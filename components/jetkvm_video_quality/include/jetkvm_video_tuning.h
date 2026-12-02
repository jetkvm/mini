#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_JETKVM_VIDEO_TUNING

/* Bench builds only. 0 keeps the firmware's value. */
#define JETKVM_VIDEO_TUNING_QP_MAX 51U
#define JETKVM_VIDEO_TUNING_RATE_KBPS_MAX (UINT32_MAX / 1000U)

/** False, and no change, when a value is above its maximum. */
bool jetkvm_video_tuning_set(uint32_t qp_max, uint32_t rate_kbps);

uint32_t jetkvm_video_tuning_qp_max(void);
uint32_t jetkvm_video_tuning_rate_kbps(void);

#endif

#ifdef __cplusplus
}
#endif
