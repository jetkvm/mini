#pragma once

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "esp_err.h"

#define CONFIG_WEBRTC_TRANSPORT_MAX_AU_BYTES 524288
#define CONFIG_LWIP_IPV6 0

#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGE(tag, format, ...) fprintf(stderr, "%s: " format "\n", tag, ##__VA_ARGS__)

#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define heap_caps_malloc(size, caps) malloc(size)
#define heap_caps_calloc(count, size, caps) calloc(count, size)
#define heap_caps_free(memory) free(memory)

typedef pthread_mutex_t StaticSemaphore_t;
typedef pthread_mutex_t *SemaphoreHandle_t;
typedef pthread_t *TaskHandle_t;
#define portMAX_DELAY 0
#define pdPASS 1
static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *memory)
{
    pthread_mutex_init(memory, NULL);
    return memory;
}
#define xSemaphoreTake(lock, ticks) ((void)pthread_mutex_lock(lock))
#define xSemaphoreGive(lock) ((void)pthread_mutex_unlock(lock))
#define vTaskDelay(ticks) ((void)usleep((ticks) * 1000U))
int xTaskCreatePinnedToCoreWithCaps(void (*entry)(void *), const char *name, uint32_t stack,
                                    void *argument, unsigned priority, TaskHandle_t *task,
                                    int core, unsigned caps);

int64_t esp_timer_get_time(void);
void esp_fill_random(void *buffer, size_t size);

typedef struct {
    size_t max_fds;
} esp_vfs_eventfd_config_t;
#define esp_vfs_eventfd_register(config) ((void)(config), ESP_OK)
int eventfd(unsigned initial, int flags);

typedef struct {
    int unused;
} jetkvm_memory_policy_reservation_t;
#define jetkvm_memory_policy_wait_reserve_psram(owner, size, ticket) ((void)(ticket), true)
#define jetkvm_memory_policy_release(ticket) ((void)(ticket))

bool jetkvm_access_admits_socket(int fd);
extern int vnc_test_port;
