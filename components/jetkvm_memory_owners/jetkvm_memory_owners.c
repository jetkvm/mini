#include "jetkvm_memory_owners.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_private/cache_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "memory_owners_table.h"

#define SLOT_COUNT 32768U
#define TASK_CACHE_SIZE 32U

typedef struct {
    TaskHandle_t task;
    int owner;
    char name[MEMORY_OWNER_NAME_BYTES];
} task_cache_entry_t;

typedef struct {
    memory_owners_t table;
    memory_owners_t snapshot;
    task_cache_entry_t task_cache[TASK_CACHE_SIZE];
    int isr_owner;
    memory_owners_slot_t slots[];
} state_t;

/* The state is in PSRAM. An interrupt handler that runs while the flash cache
 * is off cannot read PSRAM, so its blocks are not counted (skipped). */
static state_t *s_state;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_snapshot_lock;
static atomic_bool s_ready;
static atomic_uint s_skipped;

void __real_heap_caps_free(void *ptr);
void *__real_heap_caps_realloc_base(void *ptr, size_t size, uint32_t caps);

static inline __attribute__((always_inline)) bool usable(void)
{
    if (!atomic_load_explicit(&s_ready, memory_order_relaxed)) {
        return false;
    }
    if (xPortInIsrContext() && !spi_flash_cache_enabled()) {
        atomic_fetch_add_explicit(&s_skipped, 1U, memory_order_relaxed);
        return false;
    }
    return true;
}

static int current_owner(void)
{
    if (xPortInIsrContext()) {
        return s_state->isr_owner;
    }
    TaskHandle_t task = xTaskGetCurrentTaskHandle();
    const char *name = pcTaskGetName(task);
    task_cache_entry_t *entry = &s_state->task_cache[
        (((uint32_t)(uintptr_t)task >> 4) * 2654435761U) >> 27];
    /* A new task can get the handle of a deleted one. */
    if (entry->task == task &&
        strncmp(entry->name, name, MEMORY_OWNER_NAME_BYTES) == 0) {
        return entry->owner;
    }
    int owner = memory_owners_owner(&s_state->table, name,
                                    configMAX_TASK_NAME_LEN);
    if (owner != MEMORY_OWNERS_NO_OWNER) {
        entry->task = task;
        entry->owner = owner;
        memcpy(entry->name, s_state->table.owners[owner].name,
               sizeof(entry->name));
    }
    return owner;
}

static memory_owners_kind_t kind_of(void *ptr)
{
    return esp_ptr_external_ram(ptr) ? MEMORY_OWNERS_PSRAM
                                     : MEMORY_OWNERS_INTERNAL;
}

static NOINLINE_ATTR void track_alloc(void *ptr, size_t size)
{
    portENTER_CRITICAL_SAFE(&s_lock);
    memory_owners_alloc(&s_state->table, ptr, size, current_owner(),
                        kind_of(ptr));
    portEXIT_CRITICAL_SAFE(&s_lock);
}

static NOINLINE_ATTR uint64_t track_free(void *ptr)
{
    int owner = 0;
    uint32_t size = 0;
    portENTER_CRITICAL_SAFE(&s_lock);
    bool found = memory_owners_free(&s_state->table, ptr, &owner, &size);
    portEXIT_CRITICAL_SAFE(&s_lock);
    return found ? ((uint64_t)((uint32_t)owner + 1U) << 32) | size : 0;
}

static NOINLINE_ATTR void track_put_back(void *ptr, uint64_t taken)
{
    portENTER_CRITICAL_SAFE(&s_lock);
    memory_owners_alloc(&s_state->table, ptr, (uint32_t)taken,
                        (int)(taken >> 32) - 1, kind_of(ptr));
    portEXIT_CRITICAL_SAFE(&s_lock);
}

void esp_heap_trace_alloc_hook(void *ptr, size_t size, uint32_t caps)
{
    (void)caps;
    if (usable()) {
        track_alloc(ptr, size);
    }
}

/* The heap's free hook runs after the free, when another task can have the
 * address already. These wrappers take the block out before the free. The
 * heap's own calls to heap_caps_free are all in heap_caps_realloc_base. */
IRAM_ATTR void __wrap_heap_caps_free(void *ptr)
{
    if (ptr != NULL && usable()) {
        (void)track_free(ptr);
    }
    __real_heap_caps_free(ptr);
}

IRAM_ATTR void *__wrap_heap_caps_realloc_base(void *ptr, size_t size,
                                              uint32_t caps)
{
    uint64_t taken = (ptr != NULL && usable()) ? track_free(ptr) : 0;
    void *resized = __real_heap_caps_realloc_base(ptr, size, caps);
    if (resized == NULL && size != 0 && taken != 0) {
        track_put_back(ptr, taken);
    }
    return resized;
}

void jetkvm_memory_owners_note_alloc(void *ptr, size_t size)
{
    if (ptr != NULL && usable()) {
        track_alloc(ptr, size);
    }
}

void jetkvm_memory_owners_note_free(void *ptr)
{
    if (ptr != NULL && usable()) {
        (void)track_free(ptr);
    }
}

uint64_t jetkvm_memory_owners_take(void *ptr)
{
    return (ptr != NULL && usable()) ? track_free(ptr) : 0;
}

void jetkvm_memory_owners_put_back(void *ptr, uint64_t taken)
{
    if (taken != 0) {
        track_put_back(ptr, taken);
    }
}

esp_err_t jetkvm_memory_owners_init(void)
{
    state_t *state = heap_caps_calloc(
        1, sizeof(*state) + SLOT_COUNT * sizeof(memory_owners_slot_t),
        MALLOC_CAP_SPIRAM);
    SemaphoreHandle_t snapshot_lock = xSemaphoreCreateMutex();
    if (state == NULL || snapshot_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memory_owners_reset(&state->table, state->slots, SLOT_COUNT);
    state->isr_owner = memory_owners_owner(&state->table, "isr", 4);
    s_state = state;
    s_snapshot_lock = snapshot_lock;
    atomic_store(&s_ready, true);
    return ESP_OK;
}

void jetkvm_memory_owners_add_json(cJSON *root)
{
    if (!atomic_load(&s_ready)) {
        return;
    }
    xSemaphoreTake(s_snapshot_lock, portMAX_DELAY);
    memory_owners_t *now = &s_state->snapshot;
    portENTER_CRITICAL(&s_lock);
    memcpy(now, &s_state->table, sizeof(*now));
    portEXIT_CRITICAL(&s_lock);

    cJSON *json = cJSON_AddObjectToObject(root, "memoryOwners");
    cJSON *owners = json ? cJSON_AddArrayToObject(json, "owners") : NULL;
    if (owners) {
        cJSON_AddNumberToObject(json, "slots", now->slot_count);
        cJSON_AddNumberToObject(json, "used", now->used);
        cJSON_AddNumberToObject(json, "peakUsed", now->peak_used);
        cJSON_AddNumberToObject(json, "dropped", now->dropped);
        cJSON_AddNumberToObject(json, "skipped", atomic_load(&s_skipped));
        for (uint32_t i = 0; i < now->owner_count; i++) {
            const memory_owner_t *owner = &now->owners[i];
            cJSON *row = cJSON_CreateArray();
            if (row == NULL) {
                break;
            }
            cJSON_AddItemToArray(owners, row);
            cJSON_AddItemToArray(row, cJSON_CreateString(owner->name));
            cJSON_AddItemToArray(
                row, cJSON_CreateNumber(owner->bytes[MEMORY_OWNERS_INTERNAL]));
            cJSON_AddItemToArray(
                row, cJSON_CreateNumber(owner->bytes[MEMORY_OWNERS_PSRAM]));
            cJSON_AddItemToArray(row, cJSON_CreateNumber(owner->blocks));
            cJSON_AddItemToArray(
                row,
                cJSON_CreateNumber(owner->peak_bytes[MEMORY_OWNERS_INTERNAL]));
            cJSON_AddItemToArray(
                row, cJSON_CreateNumber(owner->peak_bytes[MEMORY_OWNERS_PSRAM]));
        }
    }
    xSemaphoreGive(s_snapshot_lock);
}
