/* rtp rolling buffer implementation.
 * See LICENSE and LICENSES/ for copyright and licensing notices.
 */
#include "peer_platform.h"
#include "rtp_rolling_buffer.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define WAIT_FOREVER portMAX_DELAY
#define take(sem) xSemaphoreTake((sem), WAIT_FOREVER)
#define give(sem) xSemaphoreGive(sem)

typedef struct {
    uint32_t uuid;
    uint8_t *data;
    int size;
    bool using;
    uint16_t resend_count;
    uint8_t meta_data[];
} rolling_packet_info_t;

typedef struct {
    uint8_t *pool;
    rolling_packet_info_t *packet_info;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t release_sem;
    uint32_t pool_size;
    uint32_t write_pos;
    uint16_t packet_count;
    uint16_t meta_size;
    uint16_t max_resend_limit;
    uint16_t packet_start;
    uint16_t packet_filled;
    bool freed;
} rolling_buff_t;

static inline rolling_packet_info_t *get_packet_info(rolling_buff_t *rolling, uint16_t idx)
{
    uint8_t *packet_info = (uint8_t *)rolling->packet_info;
    return (rolling_packet_info_t *)(packet_info + idx * (sizeof(rolling_packet_info_t) + rolling->meta_size));
}

static rolling_packet_info_t *search_packet(rolling_buff_t *rolling, uint32_t uuid, uint16_t *packet_idx)
{
    uint16_t filled = rolling->packet_filled;
    if (filled == 0) {
        return NULL;
    }
    uint16_t count = rolling->packet_count;
    uint16_t idx = (rolling->packet_start + filled - 1) % count;
    for (uint16_t i = 0; i < filled; i++) {
        rolling_packet_info_t *packet_info = get_packet_info(rolling, idx);
        if (packet_info->uuid == uuid) {
            *packet_idx = idx;
            return packet_info;
        }
        idx = (idx == 0) ? (count - 1) : (idx - 1);
    }
    return NULL;
}

static bool evict_oldest_locked(rolling_buff_t *rolling)
{
    uint16_t rp = rolling->packet_start;
    rolling_packet_info_t *packet_info = get_packet_info(rolling, rp);
    if (packet_info->using) {
        give(rolling->lock);
        take(rolling->release_sem);
        if (rolling->freed) {
            return false;
        }
        take(rolling->lock);
        if (rolling->packet_filled == 0) {
            return true;
        }
        rp = rolling->packet_start;
    }
    uint16_t next = rp + 1;
    if (next >= rolling->packet_count) {
        next = 0;
    }
    rolling->packet_start = next;
    rolling->packet_filled--;
    return true;
}

rtp_rolling_buf_handle_t rtp_rolling_buffer_create(rtp_rolling_buf_cfg_t *cfg)
{
    rolling_buff_t *rolling = media_lib_calloc(1, sizeof(rolling_buff_t));
    if (!rolling) {
        return NULL;
    }
    do {
        uint16_t packet_count = cfg->packet_count ? cfg->packet_count : 256;
        rolling->packet_info = media_lib_calloc(1, packet_count * (sizeof(rolling_packet_info_t) + cfg->meta_size));
        if (!rolling->packet_info) {
            break;
        }
        uint32_t pool_size = cfg->pool_size ? cfg->pool_size : 400 * 1024;
        rolling->pool = heap_caps_malloc(pool_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!rolling->pool) {
            rolling->pool = heap_caps_malloc(pool_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        }
        if (!rolling->pool) {
            break;
        }
        rolling->release_sem = xSemaphoreCreateBinary();
        if (!rolling->release_sem) {
            break;
        }
        rolling->lock = xSemaphoreCreateMutex();
        if (!rolling->lock) {
            break;
        }
        rolling->meta_size = cfg->meta_size;
        rolling->packet_count = packet_count;
        rolling->pool_size = pool_size;
        rolling->write_pos = 0;
        rolling->max_resend_limit = cfg->max_resend_limit ? cfg->max_resend_limit : 3;
        return rolling;
    } while (0);
    rtp_rolling_buffer_destroy(rolling);
    return NULL;
}

int rtp_rolling_buffer_insert(rtp_rolling_buf_handle_t handle, uint32_t uuid,
                              uint8_t *data, size_t size, uint8_t *meta_data)
{
    rolling_buff_t *rolling = handle;
    if (size > rolling->pool_size) {
        esp_log((esp_log_config_t){ .data = 1 }, "ROLLING_BUF",
                "E (%lu) %s: Size over pool %d > %d\n", esp_log_timestamp(),
                "ROLLING_BUF", size, rolling->pool_size);
        return -1;
    }
    take(rolling->lock);
    if (rolling->packet_filled == 0) {
        rolling->write_pos = 0;
    }
    if (rolling->write_pos + size > rolling->pool_size) {
        while (rolling->packet_filled > 0) {
            rolling_packet_info_t *head = get_packet_info(rolling, rolling->packet_start);
            uint32_t head_off = (uint32_t)(head->data - rolling->pool);
            if (head_off < rolling->write_pos) {
                break;
            }
            if (!evict_oldest_locked(rolling)) {
                return -1;
            }
        }
        rolling->write_pos = 0;
    }
    while (rolling->packet_filled > 0) {
        bool slot_full = rolling->packet_filled >= rolling->packet_count;
        rolling_packet_info_t *head = get_packet_info(rolling, rolling->packet_start);
        uint32_t head_off = (uint32_t)(head->data - rolling->pool);
        bool overlaps = head_off >= rolling->write_pos &&
                        head_off < rolling->write_pos + (uint32_t)size;
        if (!slot_full && !overlaps) {
            break;
        }
        if (!evict_oldest_locked(rolling)) {
            return -1;
        }
    }
    uint8_t *item = rolling->pool + rolling->write_pos;
    memcpy(item, data, size);
    rolling->write_pos += (uint32_t)size;
    if (rolling->write_pos >= rolling->pool_size) {
        rolling->write_pos = 0;
    }
    uint16_t wp = rolling->packet_start + rolling->packet_filled;
    if (wp >= rolling->packet_count) {
        wp -= rolling->packet_count;
    }
    rolling_packet_info_t *packet_info = get_packet_info(rolling, wp);
    packet_info->uuid = uuid;
    if (meta_data && rolling->meta_size) {
        memcpy(packet_info->meta_data, meta_data, rolling->meta_size);
    }
    packet_info->data = item;
    packet_info->size = (int)size;
    packet_info->using = false;
    packet_info->resend_count = 0;
    rolling->packet_filled++;
    give(rolling->lock);
    return 0;
}

int rtp_rolling_buffer_acquire(rtp_rolling_buf_handle_t handle, uint32_t uuid,
                               rtp_rolling_buf_pkt_t *pkt)
{
    rolling_buff_t *rolling = handle;
    take(rolling->lock);
    int ret = -1;
    do {
        if (rolling->packet_filled == 0) {
            break;
        }
        rolling_packet_info_t *packet_info = search_packet(rolling, uuid, &pkt->packet_idx);
        if (!packet_info) {
            break;
        }
        if (packet_info->resend_count >= rolling->max_resend_limit) {
            break;
        }
        packet_info->using = true;
        packet_info->resend_count++;
        pkt->data = packet_info->data;
        pkt->size = packet_info->size;
        pkt->meta_data = packet_info->meta_data;
        ret = 0;
    } while (0);
    give(rolling->lock);
    return ret;
}

int rtp_rolling_buffer_release(rtp_rolling_buf_handle_t handle, rtp_rolling_buf_pkt_t *pkt)
{
    rolling_buff_t *rolling = handle;
    take(rolling->lock);
    if (pkt->packet_idx >= rolling->packet_count) {
        give(rolling->lock);
        return -1;
    }
    rolling_packet_info_t *packet_info = get_packet_info(rolling, pkt->packet_idx);
    if (packet_info->using) {
        packet_info->using = false;
        give(rolling->release_sem);
    }
    give(rolling->lock);
    return 0;
}

void rtp_rolling_buffer_destroy(rtp_rolling_buf_handle_t handle)
{
    rolling_buff_t *rolling = handle;
    rolling->freed = true;
    if (rolling->release_sem) {
        give(rolling->release_sem);
    }
    if (rolling->lock) {
        take(rolling->lock);
        give(rolling->lock);
        vSemaphoreDelete(rolling->lock);
    }
    if (rolling->release_sem) {
        vSemaphoreDelete(rolling->release_sem);
    }
    if (rolling->packet_info) {
        media_lib_free(rolling->packet_info);
        rolling->packet_info = NULL;
    }
    if (rolling->pool) {
        heap_caps_free(rolling->pool);
        rolling->pool = NULL;
    }
    media_lib_free(rolling);
}
