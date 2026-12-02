#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#if CONFIG_JETKVM_MEMORY_OWNERS

/* Counts from this call on. Blocks from before it are in no count. */
esp_err_t jetkvm_memory_owners_init(void);

/* For a heap that the system heap's hooks do not see. Note a free before
 * the heap frees the block: after it, another task can get the address.
 * For a realloc, take the block out before it, and put it back if the
 * realloc fails or note the result as an allocation. */
void jetkvm_memory_owners_note_alloc(void *ptr, size_t size);
void jetkvm_memory_owners_note_free(void *ptr);
uint64_t jetkvm_memory_owners_take(void *ptr);
void jetkvm_memory_owners_put_back(void *ptr, uint64_t taken);

void jetkvm_memory_owners_add_json(struct cJSON *root);

#else

static inline esp_err_t jetkvm_memory_owners_init(void)
{
    return ESP_OK;
}

static inline void jetkvm_memory_owners_note_alloc(void *ptr, size_t size)
{
    (void)ptr;
    (void)size;
}

static inline void jetkvm_memory_owners_note_free(void *ptr)
{
    (void)ptr;
}

static inline uint64_t jetkvm_memory_owners_take(void *ptr)
{
    (void)ptr;
    return 0;
}

static inline void jetkvm_memory_owners_put_back(void *ptr, uint64_t taken)
{
    (void)ptr;
    (void)taken;
}

static inline void jetkvm_memory_owners_add_json(struct cJSON *root)
{
    (void)root;
}

#endif

#ifdef __cplusplus
}
#endif
