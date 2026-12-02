#include "memory_owners_table.h"

#include <string.h>

#define KIND_BIT 0x8000U
#define OWNER_MASK 0x7fffU

static uint32_t home_of(const memory_owners_t *table, uintptr_t ptr)
{
    uint32_t hash = (uint32_t)(ptr >> 2) * 2654435761U;
    return (hash ^ (hash >> 15)) & (table->slot_count - 1U);
}

static memory_owners_slot_t *find(const memory_owners_t *table, uintptr_t ptr)
{
    if (!table->slots || ptr == 0) {
        return NULL;
    }
    uint32_t mask = table->slot_count - 1U;
    for (uint32_t i = home_of(table, ptr);; i = (i + 1U) & mask) {
        memory_owners_slot_t *slot = &table->slots[i];
        if (slot->ptr == ptr) {
            return slot;
        }
        if (slot->ptr == 0) {
            return NULL;
        }
    }
}

static void add_bytes(memory_owner_t *owner, memory_owners_kind_t kind,
                      uint32_t size)
{
    owner->bytes[kind] += size;
    if (owner->bytes[kind] > owner->peak_bytes[kind]) {
        owner->peak_bytes[kind] = owner->bytes[kind];
    }
}

static void release(memory_owners_t *table, memory_owners_slot_t *slot)
{
    memory_owner_t *owner = &table->owners[slot->owner_and_kind & OWNER_MASK];
    owner->bytes[(slot->owner_and_kind & KIND_BIT) ? MEMORY_OWNERS_PSRAM
                                                   : MEMORY_OWNERS_INTERNAL] -= slot->size;
    owner->blocks--;
    table->used--;

    uint32_t mask = table->slot_count - 1U;
    uint32_t hole = (uint32_t)(slot - table->slots);
    for (uint32_t i = (hole + 1U) & mask; table->slots[i].ptr != 0;
         i = (i + 1U) & mask) {
        uint32_t home = home_of(table, table->slots[i].ptr);
        if (((i - home) & mask) >= ((i - hole) & mask)) {
            table->slots[hole] = table->slots[i];
            hole = i;
        }
    }
    memset(&table->slots[hole], 0, sizeof(table->slots[hole]));
}

void memory_owners_reset(memory_owners_t *table, memory_owners_slot_t *slots,
                         uint32_t slot_count)
{
    memset(table, 0, sizeof(*table));
    table->slots = slots;
    table->slot_count = slot_count;
}

int memory_owners_owner(memory_owners_t *table, const char *name,
                        size_t name_bytes)
{
    char key[MEMORY_OWNER_NAME_BYTES] = {0};
    size_t length = 0;
    while (length < name_bytes && length < MEMORY_OWNER_NAME_BYTES - 1U &&
           name[length] != '\0') {
        key[length] = name[length];
        length++;
    }
    for (uint32_t i = 0; i < table->owner_count; i++) {
        if (memcmp(table->owners[i].name, key, sizeof(key)) == 0) {
            return (int)i;
        }
    }
    if (table->owner_count == MEMORY_OWNERS_MAX) {
        return MEMORY_OWNERS_NO_OWNER;
    }
    memcpy(table->owners[table->owner_count].name, key, sizeof(key));
    return (int)table->owner_count++;
}

void memory_owners_alloc(memory_owners_t *table, void *ptr, size_t size,
                         int owner, memory_owners_kind_t kind)
{
    uintptr_t key = (uintptr_t)ptr;
    memory_owners_slot_t *slot = find(table, key);
    if (slot) {
        release(table, slot);
    }
    if (!table->slots || key == 0 || owner < 0 ||
        (uint32_t)owner >= table->owner_count ||
        table->used + 1U > table->slot_count - table->slot_count / 4U) {
        table->dropped++;
        return;
    }
    uint32_t mask = table->slot_count - 1U;
    uint32_t i = home_of(table, key);
    while (table->slots[i].ptr != 0) {
        i = (i + 1U) & mask;
    }
    slot = &table->slots[i];
    slot->ptr = key;
    slot->size = (uint32_t)size;
    slot->owner_and_kind =
        (uint16_t)((uint32_t)owner | (kind == MEMORY_OWNERS_PSRAM ? KIND_BIT : 0U));
    if (++table->used > table->peak_used) {
        table->peak_used = table->used;
    }
    memory_owner_t *entry = &table->owners[owner];
    entry->blocks++;
    add_bytes(entry, kind, slot->size);
}

bool memory_owners_free(memory_owners_t *table, void *ptr, int *owner,
                        uint32_t *size)
{
    memory_owners_slot_t *slot = find(table, (uintptr_t)ptr);
    if (!slot) {
        return false;
    }
    if (owner) {
        *owner = slot->owner_and_kind & OWNER_MASK;
    }
    if (size) {
        *size = slot->size;
    }
    release(table, slot);
    return true;
}
