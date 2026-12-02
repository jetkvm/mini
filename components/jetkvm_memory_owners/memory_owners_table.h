#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MEMORY_OWNERS_MAX 48U
#define MEMORY_OWNER_NAME_BYTES 16U
#define MEMORY_OWNERS_NO_OWNER (-1)

typedef enum {
    MEMORY_OWNERS_INTERNAL = 0,
    MEMORY_OWNERS_PSRAM = 1,
    MEMORY_OWNERS_KINDS = 2,
} memory_owners_kind_t;

typedef struct {
    uintptr_t ptr;
    uint32_t size;
    uint16_t owner_and_kind;
} memory_owners_slot_t;

typedef struct {
    char name[MEMORY_OWNER_NAME_BYTES];
    uint32_t bytes[MEMORY_OWNERS_KINDS];
    uint32_t peak_bytes[MEMORY_OWNERS_KINDS];
    uint32_t blocks;
} memory_owner_t;

typedef struct {
    memory_owners_slot_t *slots;
    uint32_t slot_count;
    uint32_t used;
    uint32_t peak_used;
    uint32_t dropped;
    uint32_t owner_count;
    memory_owner_t owners[MEMORY_OWNERS_MAX];
} memory_owners_t;

/* slot_count is a power of two. The caller gives zeroed slots. */
void memory_owners_reset(memory_owners_t *table, memory_owners_slot_t *slots,
                         uint32_t slot_count);

/* The index of the owner with this name, added when it is new.
 * MEMORY_OWNERS_NO_OWNER when the list is full. */
int memory_owners_owner(memory_owners_t *table, const char *name,
                        size_t name_bytes);

/* A block at a pointer that the table has already replaces that block: its
 * free did not reach the table. */
void memory_owners_alloc(memory_owners_t *table, void *ptr, size_t size,
                         int owner, memory_owners_kind_t kind);

/* Removes the block. False when the table does not have the pointer. With
 * owner and size, gives what memory_owners_alloc needs to put it back. */
bool memory_owners_free(memory_owners_t *table, void *ptr, int *owner,
                        uint32_t *size);

#ifdef __cplusplus
}
#endif
