#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101

typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef struct task *TaskHandle_t;
typedef struct mutex *SemaphoreHandle_t;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portMAX_DELAY UINT32_MAX
#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(ms) (ms)
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))

SemaphoreHandle_t xSemaphoreCreateMutex(void);
void xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticks);
void xSemaphoreGive(SemaphoreHandle_t mutex);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
void xTaskNotifyGive(TaskHandle_t task);
BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*run)(void *), const char *name,
                                           uint32_t stack, void *arg, unsigned priority,
                                           TaskHandle_t *task, int core, uint32_t caps);

#define MALLOC_CAP_SPIRAM 1U
#define MALLOC_CAP_8BIT 2U
void *heap_caps_malloc(size_t size, uint32_t caps);
void heap_caps_free(void *block);
int64_t esp_timer_get_time(void);

typedef struct {
    size_t internal_bytes, psram_bytes, psram_largest_block;
} jetkvm_memory_policy_request_t;
typedef struct {
    bool active;
} jetkvm_memory_policy_reservation_t;
bool jetkvm_memory_policy_reserve(const char *owner,
                                  const jetkvm_memory_policy_request_t *request,
                                  jetkvm_memory_policy_reservation_t *reservation);
void jetkvm_memory_policy_release(jetkvm_memory_policy_reservation_t *reservation);

typedef struct {
    uint8_t bFrameIndex;
    uint32_t dwFrameInterval, dwMaxPayloadTransferSize;
} video_probe_and_commit_control_t;
#define VIDEO_ERROR_NONE 0
#define VIDEO_ERROR_OUT_OF_RANGE 4
#define TUSB_SPEED_HIGH 2
int tud_speed_get(void);
bool tud_video_n_streaming(uint_fast8_t control, uint_fast8_t stream);
bool tud_video_n_frame_xfer(uint_fast8_t control, uint_fast8_t stream,
                            void *buffer, size_t size);
