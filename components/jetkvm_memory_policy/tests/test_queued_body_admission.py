#!/usr/bin/env python3
"""An upload whose body is queued in lwIP when a memory request is judged:
the upload's own request, or one of another owner while the upload runs.

The queued frames are in PSRAM and are part of the TCP window that the upload
charges. Numbers from a refusal on an Ethernet Mini: 262,144 B of body queued,
a 1,310,720 B window and a 6,144 B writer stack.
"""

from pathlib import Path
import os
import re
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / 'jetkvm_memory_policy.c').read_text()
HEADER = (ROOT / 'include/jetkvm_memory_policy.h').read_text()


def function(name):
    match = re.search(r'(?:static )?(?:(?:bool|void|esp_err_t|int32_t|size_t) |jetkvm_memory_policy_tls_admission_t \*)' + name + r'\([^;]*?\)\s*\{', SOURCE, re.S)
    assert match, name
    depth, end = 1, match.end()
    while depth:
        depth += (SOURCE[end] == '{') - (SOURCE[end] == '}')
        end += 1
    return SOURCE[match.start():end]


logic = '\n'.join(function(name) for name in (
    'has_projected_floor', 'projected_headroom', 'record_tls_admission', 'watch_held_tls',
    'request_shape_valid', 'held_psram_allocated', 'read_free_and_held_psram', 'psram_fits', 'request_fits',
    'video_rebuild_blocks', 'reserve_with_domain', 'jetkvm_memory_policy_reserve',
    'jetkvm_memory_policy_reserve_psram', 'reserve_tls_with_domain',
    'jetkvm_memory_policy_reserve_tls', 'jetkvm_memory_policy_release',
    'jetkvm_memory_policy_shrink',
))
macros = []
for name in sorted(set(re.findall(r'JETKVM_MEMORY_\w+', logic))):
    match = re.search(r'^#define ' + name + r'\s+((?:[^\n]*\\\n)*[^\n]*)', HEADER, re.M)
    assert match, name
    macros.append(match.group(0))
types = [value for value in re.findall(r'typedef struct \{.*?\} \w+;', HEADER, re.S)
         if value.endswith((' jetkvm_memory_policy_snapshot_t;',
                            ' jetkvm_memory_policy_request_t;',
                            ' jetkvm_memory_policy_reservation_t;',
                            ' jetkvm_memory_policy_tls_admission_t;'))]
assert len(types) == 4
slot = re.search(r'typedef struct \{.*?\} reservation_slot_t;', SOURCE, re.S).group(0)
prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
'''
mock = r'''
/* The Ethernet board: no blocks of the Wi-Fi link in a TLS reservation. */
#define JETKVM_MEMORY_TLS_LINK_BLOCKS 0U
#define JETKVM_MEMORY_WIFI_LINK_BLOCK_BYTES 1604U
typedef int esp_err_t;
#define MALLOC_CAP_INTERNAL 1U
#define MALLOC_CAP_8BIT 2U
#define MALLOC_CAP_DMA 4U
#define MALLOC_CAP_SPIRAM 8U
#define portMAX_DELAY UINT32_MAX
#define pdTRUE 1
#define ESP_LOGW(...) ((void)0)
static jetkvm_memory_policy_snapshot_t memory;
static int mutex_storage;
static void *s_reservation_mutex = &mutex_storage;
static bool held;
static bool core_locked;
static int queue, arriving, step = 3, moves[3];
static void frames_move(int bytes);
static void next_reading(void);
static reservation_slot_t s_reservations[JETKVM_MEMORY_RESERVATION_SLOTS];
static uint32_t s_next_reservation_generation = 1;
static struct { bool active; size_t working_set_bytes; } s_video_rebuild;
static jetkvm_memory_policy_tls_admission_t
    tls_admission_storage[JETKVM_MEMORY_TLS_ADMISSION_OWNERS];
static jetkvm_memory_policy_tls_admission_t *s_tls_admissions = tls_admission_storage;
static atomic_uint s_admission_denials, s_video_rebuild_blocked_materializations;
static int xSemaphoreTake(void *mutex, uint32_t ticks) {
    assert(mutex == &mutex_storage && ticks == portMAX_DELAY && !held);
    held = true; return pdTRUE;
}
static void xSemaphoreGive(void *mutex) {
    assert(mutex == &mutex_storage && held); held = false;
}
/* The timer that reads free memory while a TLS reservation is held does
 * not run in this test. */
static void watch_run_locked(bool run) { (void)run; }
static size_t heap_caps_get_free_size(unsigned caps) {
    if (caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) return memory.internal_free;
    if (caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)) return memory.dma_free;
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    next_reading();
    return memory.psram_free;
}
/* Frames that lwIP queues (positive) or the upload reads (negative). */
static void frames_move(int bytes) {
    queue += bytes;
    memory.psram_free -= bytes;
}
/* What the frames do before each reading of free PSRAM or the queue. lwIP
 * queues frames only with its core locked, so those wait for the unlock. */
static void next_reading(void) {
    const int bytes = step < 3 ? moves[step++] : 0;
    if (bytes > 0 && core_locked) arriving += bytes;
    else frames_move(bytes);
}
static void LOCK_TCPIP_CORE(void) { assert(held && !core_locked); core_locked = true; }
static void UNLOCK_TCPIP_CORE(void) {
    assert(core_locked);
    core_locked = false;
    frames_move(arriving);
    arriving = 0;
}
static size_t queue_now(const void *context) {
    assert(held && context == &queue);
    next_reading();
    return (size_t)queue;
}
static size_t heap_caps_get_largest_free_block(unsigned caps) {
    if (caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) return memory.internal_largest;
    if (caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)) return memory.dma_largest;
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); return memory.psram_largest;
}
'''
cases = r'''
#define WINDOW 1310720U
#define STACK 6144U
#define QUEUED 262144U
#define SESSION 2228224U

static bool upload_fits(size_t queued, jetkvm_memory_policy_reservation_t *upload) {
    const jetkvm_memory_policy_request_t request = {
        .psram_bytes = WINDOW + STACK, .psram_largest_block = STACK,
        .psram_allocated_bytes = queued,
    };
    return jetkvm_memory_policy_reserve("http-storage-upload", &request, upload);
}

static bool psram_fits_now(size_t size) {
    jetkvm_memory_policy_reservation_t ticket = {0};
    const bool admitted = jetkvm_memory_policy_reserve_psram("other", size, &ticket);
    jetkvm_memory_policy_release(&ticket);
    return admitted;
}

/* Whether a session of SESSION bytes fits while an upload holds the window,
 * with `fill` of it queued. At margin 0 free PSRAM holds the floor, the whole
 * window and the session exactly. */
static bool psram_fits_beside_upload(int fill, int margin, int first, int second, int third) {
    jetkvm_memory_policy_reservation_t upload = {0};
    memory.psram_free = 32U * 1024U * 1024U;
    assert(upload_fits(0U, &upload));
    const jetkvm_memory_policy_request_t window = {
        .psram_bytes = WINDOW, .psram_allocated_now = queue_now,
        .psram_allocated_context = &queue,
    };
    assert(jetkvm_memory_policy_shrink(&upload, &window));
    queue = 0;
    memory.psram_free = JETKVM_MEMORY_PSRAM_ADMISSION_FLOOR_BYTES + WINDOW + SESSION + margin;
    frames_move(fill);
    step = 0;
    moves[0] = first;
    moves[1] = second;
    moves[2] = third;
    const jetkvm_memory_policy_request_t session = {
        .psram_bytes = SESSION, .psram_largest_block = 1048576,
    };
    jetkvm_memory_policy_reservation_t peer = {0};
    const bool fits = jetkvm_memory_policy_reserve("webrtc-peer", &session, &peer);
    step = 3;
    assert(!core_locked);
    jetkvm_memory_policy_release(&peer);
    jetkvm_memory_policy_release(&upload);
    return fits;
}

int main(void) {
    memory = (jetkvm_memory_policy_snapshot_t) {
        .internal_free = 190843, .dma_free = 151767,
        .psram_largest = 5767168, .internal_largest = 65536, .dma_largest = 65536,
    };
    jetkvm_memory_policy_reservation_t upload = {0};

    /* What free PSRAM shows with the body queued: the upload fits, without
     * the queued bytes it would not. */
    memory.psram_free = JETKVM_MEMORY_PSRAM_ADMISSION_FLOOR_BYTES + WINDOW + STACK - QUEUED;
    assert(!upload_fits(0U, &upload) && !upload.active);
    assert(upload_fits(QUEUED, &upload) && upload.active);
    jetkvm_memory_policy_release(&upload);
    memory.psram_free -= 1U;
    assert(!upload_fits(QUEUED, &upload));

    /* The queued bytes are no more than the request. */
    memory.psram_free = 32U * 1024U * 1024U;
    const jetkvm_memory_policy_request_t more = {
        .psram_bytes = WINDOW, .psram_allocated_bytes = WINDOW + 1U,
    };
    assert(!jetkvm_memory_policy_reserve("http-storage-upload", &more, &upload));

    /* Until the upload says how much of the window is queued, another owner is
     * judged against all of it. */
    assert(upload_fits(QUEUED, &upload));
    memory.psram_free = JETKVM_MEMORY_PSRAM_ADMISSION_FLOOR_BYTES + WINDOW + STACK + 4096U;
    assert(psram_fits_now(4096U) && !psram_fits_now(4097U));
    jetkvm_memory_policy_release(&upload);

    /* The upload runs, and a browser session asks for memory. With room for
     * both at an empty queue, the session fits at each fill of the queue,
     * and with one byte less it fits at none. */
    for (int fill = 0; fill <= (int)WINDOW; fill += (int)WINDOW / 8) {
        assert(!psram_fits_beside_upload(fill, -1, 0, 0, 0));
        assert(psram_fits_beside_upload(fill, 0, 0, 0, 0));
    }
    /* Frames that the upload reads or lwIP queues around the readings, also
     * the same number of both, do not count twice. */
    for (int first = -4096; first <= 4096; first += 4096)
        for (int second = -4096; second <= 4096; second += 4096)
            for (int third = -4096; third <= 4096; third += 4096)
                assert(!psram_fits_beside_upload(QUEUED, -1, first, second, third));
    /* More in the queue than the window does not add room. */
    assert(!psram_fits_beside_upload((int)WINDOW + 4096, 0, 0, 0, 0));
    assert(!held);
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='p4-queued-body-admission-') as temporary:
    directory = Path(temporary)
    source = directory / 'test.c'
    executable = directory / 'test'
    source.write_text('\n'.join([prefix, *macros, *types, slot, mock, logic, cases]))
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    str(source), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True,
                   env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})
print('queued upload body counted once, at its own admission and for a session beside it: PASS')
