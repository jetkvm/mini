#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory_owners_table.h"

#define SLOTS 64U
#define BLOCKS 40U

static memory_owners_slot_t slots[SLOTS];
static memory_owners_t table;

static void *at(uintptr_t address)
{
    return (void *)address;
}

static void start(void)
{
    memset(slots, 0, sizeof(slots));
    memory_owners_reset(&table, slots, SLOTS);
}

static void test_an_owner_has_the_bytes_of_its_live_blocks_by_kind(void)
{
    start();
    int video = memory_owners_owner(&table, "video", 16);
    int mqtt = memory_owners_owner(&table, "mqtt", 16);
    assert(video == 0 && mqtt == 1);
    assert(memory_owners_owner(&table, "video", 16) == video);

    memory_owners_alloc(&table, at(0x1000), 100, video, MEMORY_OWNERS_INTERNAL);
    memory_owners_alloc(&table, at(0x2000), 5000, video, MEMORY_OWNERS_PSRAM);
    memory_owners_alloc(&table, at(0x3000), 64, mqtt, MEMORY_OWNERS_INTERNAL);
    assert(table.owners[video].bytes[MEMORY_OWNERS_INTERNAL] == 100);
    assert(table.owners[video].bytes[MEMORY_OWNERS_PSRAM] == 5000);
    assert(table.owners[video].blocks == 2);
    assert(table.owners[mqtt].bytes[MEMORY_OWNERS_INTERNAL] == 64);

    memory_owners_free(&table, at(0x2000), NULL, NULL);
    memory_owners_free(&table, at(0x3000), NULL, NULL);
    assert(table.owners[video].bytes[MEMORY_OWNERS_PSRAM] == 0);
    assert(table.owners[video].peak_bytes[MEMORY_OWNERS_PSRAM] == 5000);
    assert(table.owners[video].blocks == 1);
    assert(table.owners[mqtt].bytes[MEMORY_OWNERS_INTERNAL] == 0);
    assert(table.owners[mqtt].blocks == 0);
    assert(table.used == 1 && table.peak_used == 3 && table.dropped == 0);
}

static void test_a_block_that_another_task_frees_leaves_the_task_that_allocated_it(void)
{
    start();
    int peer = memory_owners_owner(&table, "webrtc_peer", 16);
    int lwip = memory_owners_owner(&table, "tiT", 16);
    memory_owners_alloc(&table, at(0x1000), 1500, lwip, MEMORY_OWNERS_INTERNAL);
    memory_owners_free(&table, at(0x1000), NULL, NULL);
    assert(table.owners[lwip].bytes[MEMORY_OWNERS_INTERNAL] == 0);
    assert(table.owners[peer].bytes[MEMORY_OWNERS_INTERNAL] == 0);
}

static void test_a_block_at_a_pointer_that_the_table_has_replaces_the_old_block(void)
{
    start();
    int first = memory_owners_owner(&table, "first", 16);
    int second = memory_owners_owner(&table, "second", 16);
    memory_owners_alloc(&table, at(0x1000), 100, first, MEMORY_OWNERS_PSRAM);
    memory_owners_alloc(&table, at(0x1000), 300, second, MEMORY_OWNERS_INTERNAL);
    assert(table.owners[first].bytes[MEMORY_OWNERS_PSRAM] == 0);
    assert(table.owners[first].blocks == 0);
    assert(table.owners[second].bytes[MEMORY_OWNERS_INTERNAL] == 300);
    assert(table.owners[second].blocks == 1);
    assert(table.used == 1);
}

static void test_a_removed_block_goes_back_with_its_owner_and_size(void)
{
    start();
    int task = memory_owners_owner(&table, "task", 16);
    int other = memory_owners_owner(&table, "other", 16);
    memory_owners_alloc(&table, at(0x1000), 100, other, MEMORY_OWNERS_INTERNAL);
    memory_owners_alloc(&table, at(0x2000), 700, task, MEMORY_OWNERS_PSRAM);

    int owner = MEMORY_OWNERS_NO_OWNER;
    uint32_t size = 0;
    assert(memory_owners_free(&table, at(0x2000), &owner, &size));
    assert(owner == task && size == 700);
    assert(table.owners[task].bytes[MEMORY_OWNERS_PSRAM] == 0);
    memory_owners_alloc(&table, at(0x2000), size, owner, MEMORY_OWNERS_PSRAM);
    assert(table.owners[task].bytes[MEMORY_OWNERS_PSRAM] == 700);
    assert(table.owners[task].blocks == 1);

    assert(!memory_owners_free(&table, at(0x7000), &owner, &size));
    assert(owner == task && size == 700);
    assert(table.used == 2);
}

static void test_a_free_of_a_block_from_before_the_table_changes_nothing(void)
{
    start();
    int task = memory_owners_owner(&table, "task", 16);
    memory_owners_alloc(&table, at(0x1000), 100, task, MEMORY_OWNERS_INTERNAL);
    memory_owners_free(&table, at(0x9000), NULL, NULL);
    assert(table.owners[task].bytes[MEMORY_OWNERS_INTERNAL] == 100);
    assert(table.used == 1);
}

static void test_a_full_table_and_a_full_owner_list_count_what_they_drop(void)
{
    start();
    int task = memory_owners_owner(&table, "task", 16);
    uint32_t room = SLOTS - SLOTS / 4U;
    for (uint32_t i = 0; i < room + 5U; i++) {
        memory_owners_alloc(&table, at(0x1000 + i * 16U), 10, task, MEMORY_OWNERS_INTERNAL);
    }
    assert(table.used == room && table.dropped == 5);
    assert(table.owners[task].bytes[MEMORY_OWNERS_INTERNAL] == room * 10U);
    for (uint32_t i = 0; i < room + 5U; i++) {
        memory_owners_free(&table, at(0x1000 + i * 16U), NULL, NULL);
    }
    assert(table.used == 0 && table.owners[task].bytes[MEMORY_OWNERS_INTERNAL] == 0);

    start();
    char name[16];
    for (uint32_t i = 0; i < MEMORY_OWNERS_MAX; i++) {
        snprintf(name, sizeof(name), "task%u", (unsigned)i);
        assert(memory_owners_owner(&table, name, sizeof(name)) == (int)i);
    }
    assert(memory_owners_owner(&table, "one more", 16) == MEMORY_OWNERS_NO_OWNER);
    memory_owners_alloc(&table, at(0x1000), 10, MEMORY_OWNERS_NO_OWNER, MEMORY_OWNERS_INTERNAL);
    assert(table.used == 0 && table.dropped == 1);
}

static void test_a_name_is_cut_at_15_bytes_and_at_the_given_length(void)
{
    start();
    int long_name = memory_owners_owner(&table, "0123456789abcdefXYZ", 19);
    assert(strcmp(table.owners[long_name].name, "0123456789abcde") == 0);
    assert(memory_owners_owner(&table, "0123456789abcdeQ", 16) == long_name);
    const char unterminated[4] = {'h', 't', 't', 'p'};
    int cut = memory_owners_owner(&table, unterminated, sizeof(unterminated));
    assert(strcmp(table.owners[cut].name, "http") == 0);
}

static void test_random_blocks_in_a_small_table_match_a_plain_list(void)
{
    start();
    struct { uint32_t size; int owner; memory_owners_kind_t kind; } live[BLOCKS] = {0};
    int owners[3];
    owners[0] = memory_owners_owner(&table, "a", 16);
    owners[1] = memory_owners_owner(&table, "b", 16);
    owners[2] = memory_owners_owner(&table, "c", 16);
    srand(7);
    for (int step = 0; step < 200000; step++) {
        uint32_t block = (uint32_t)rand() % BLOCKS;
        void *ptr = at(0x40000000U + block * 4U * SLOTS);
        if (live[block].size == 0) {
            live[block].size = 1U + (uint32_t)rand() % 5000U;
            live[block].owner = owners[rand() % 3];
            live[block].kind = (rand() & 1) ? MEMORY_OWNERS_PSRAM : MEMORY_OWNERS_INTERNAL;
            memory_owners_alloc(&table, ptr, live[block].size, live[block].owner, live[block].kind);
        } else if (rand() % 4 == 0) {
            live[block].size = 1U + (uint32_t)rand() % 5000U;
            live[block].owner = owners[rand() % 3];
            live[block].kind = MEMORY_OWNERS_INTERNAL;
            memory_owners_alloc(&table, ptr, live[block].size, live[block].owner, live[block].kind);
        } else {
            live[block].size = 0;
            memory_owners_free(&table, ptr, NULL, NULL);
        }
        if (step % 997 != 0) {
            continue;
        }
        uint32_t expected[3][MEMORY_OWNERS_KINDS] = {{0}};
        uint32_t blocks[3] = {0};
        uint32_t used = 0;
        for (uint32_t i = 0; i < BLOCKS; i++) {
            if (live[i].size != 0) {
                expected[live[i].owner][live[i].kind] += live[i].size;
                blocks[live[i].owner]++;
                used++;
            }
        }
        assert(table.used == used && table.dropped == 0);
        for (int owner = 0; owner < 3; owner++) {
            assert(table.owners[owner].blocks == blocks[owner]);
            for (int kind = 0; kind < MEMORY_OWNERS_KINDS; kind++) {
                assert(table.owners[owner].bytes[kind] == expected[owner][kind]);
            }
        }
    }
}

int main(void)
{
    test_an_owner_has_the_bytes_of_its_live_blocks_by_kind();
    test_a_block_that_another_task_frees_leaves_the_task_that_allocated_it();
    test_a_block_at_a_pointer_that_the_table_has_replaces_the_old_block();
    test_a_removed_block_goes_back_with_its_owner_and_size();
    test_a_free_of_a_block_from_before_the_table_changes_nothing();
    test_a_full_table_and_a_full_owner_list_count_what_they_drop();
    test_a_name_is_cut_at_15_bytes_and_at_the_given_length();
    test_random_blocks_in_a_small_table_match_a_plain_list();
    puts("memory owners table: ok");
    return 0;
}
