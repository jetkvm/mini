#pragma once
#include <stdlib.h>
#define MALLOC_CAP_INTERNAL 0x800
#define MALLOC_CAP_8BIT 0x4
#define MALLOC_CAP_SPIRAM 0x400
static inline void *heap_caps_malloc(size_t size, unsigned caps) { (void)caps; return malloc(size); }
static inline void *heap_caps_calloc(size_t count, size_t size, unsigned caps) { (void)caps; return calloc(count, size); }
static inline void heap_caps_free(void *memory) { free(memory); }
