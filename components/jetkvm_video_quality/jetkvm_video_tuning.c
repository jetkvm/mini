#include "jetkvm_video_tuning.h"

static uint32_t s_qp_max;
static uint32_t s_rate_kbps;

bool jetkvm_video_tuning_set(uint32_t qp_max, uint32_t rate_kbps)
{
    if (qp_max > JETKVM_VIDEO_TUNING_QP_MAX ||
        rate_kbps > JETKVM_VIDEO_TUNING_RATE_KBPS_MAX) {
        return false;
    }
    __atomic_store_n(&s_qp_max, qp_max, __ATOMIC_RELEASE);
    __atomic_store_n(&s_rate_kbps, rate_kbps, __ATOMIC_RELEASE);
    return true;
}

uint32_t jetkvm_video_tuning_qp_max(void)
{
    return __atomic_load_n(&s_qp_max, __ATOMIC_ACQUIRE);
}

uint32_t jetkvm_video_tuning_rate_kbps(void)
{
    return __atomic_load_n(&s_rate_kbps, __ATOMIC_ACQUIRE);
}
