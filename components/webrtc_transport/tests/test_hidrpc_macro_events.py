#!/usr/bin/env python3
"""Keyboard macro state reports (production code): each start and end of a
run goes to the browser once and in order. A full DataChannel delays them but
does not drop them, and an event that the send queue loses is sent again,
since the browser waits for the end of its run."""
from pathlib import Path
import re
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]
source = (component / 'webrtc_data_channels.c').read_text()


def function(signature):
    start = source.index(signature)
    pos = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[start:pos]


functions = '\n'.join(function(s) for s in (
    'static void queue_hidrpc_state_locked(',
    'static uint32_t macro_event_lost_locked(',
    'static void settle_macro_events_locked(',
    'void send_one_pending_hidrpc_state(',
))
defines = '\n'.join(re.findall(r'#define JETKVM_HIDRPC_STATE_\w+ .*', source))
stat_fields = sorted(set(re.findall(r'ctx->stats\.(\w+)', functions)))

program = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
''' + defines + r'''
#define JETKVM_HID_INPUT_MACRO_EVENT_COUNT 16U
#define ESP_PEER_DATA_CHANNEL_DATA 1
#define HID_STREAM 3
typedef enum {
    WEBRTC_HIDRPC_STATE_KEYBOARD_LEDS,
    WEBRTC_HIDRPC_STATE_KEYS_DOWN,
    WEBRTC_HIDRPC_STATE_KEYBOARD_MACRO,
    WEBRTC_HIDRPC_STATE_COUNT,
} webrtc_hidrpc_state_kind_t;
#define WEBRTC_HIDRPC_STATE_MASK(kind) (1U << (unsigned)(kind))
#define WEBRTC_HIDRPC_STATE_ALL_MASK ((1U << WEBRTC_HIDRPC_STATE_COUNT) - 1U)
typedef struct { uint8_t leds; } webrtc_rpc_hid_state_t;
typedef struct { bool active; uint8_t run; } jetkvm_hid_input_macro_event_t;
typedef struct { uint32_t queued; uint32_t waiting[32]; unsigned count; } data_channel_queue_t;
static int lock_depth;
#define portENTER_CRITICAL(mux) do {(void)(mux); assert(!lock_depth); ++lock_depth;} while(0)
#define portEXIT_CRITICAL(mux) do {(void)(mux); assert(lock_depth==1); --lock_depth;} while(0)
typedef struct {
    int lock;
    data_channel_queue_t send_queue;
    uint32_t active_peer_generation, active_peer_session;
    uint16_t hidrpc_data_channel_stream_id;
    uint32_t hidrpc_state_pending_mask;
    uint32_t hidrpc_state_revision[WEBRTC_HIDRPC_STATE_COUNT];
    uint8_t hidrpc_state_retry_count[WEBRTC_HIDRPC_STATE_COUNT];
    int64_t hidrpc_state_retry_not_before_us[WEBRTC_HIDRPC_STATE_COUNT];
    uint8_t hidrpc_state_cursor;
    bool hidrpc_macro_observed_valid;
    jetkvm_hid_input_macro_event_t
        hidrpc_macro_events[JETKVM_HID_INPUT_MACRO_EVENT_COUNT];
    uint32_t hidrpc_macro_event_numbers[JETKVM_HID_INPUT_MACRO_EVENT_COUNT];
    uint32_t hidrpc_macro_events_accepted;
    uint32_t hidrpc_macro_events_sent, hidrpc_macro_events_read;
    bool hidrpc_macro_active;
    uint8_t hidrpc_macro_run;
    webrtc_rpc_hid_state_t rpc_event_last_hid;
    struct { /* STATS */ } stats;
} transport_ctx_t;
static bool hidrpc_state_session_current_locked(const transport_ctx_t *ctx)
{(void)ctx; return true;}
static bool data_channel_queue_holds(const data_channel_queue_t *queue,
                                     uint16_t stream_id, uint32_t last)
{
    assert(stream_id == HID_STREAM);
    return queue->count != 0 && queue->waiting[0] <= last;
}
static bool webrtc_hidrpc_state_render(
    webrtc_hidrpc_state_kind_t kind, const webrtc_rpc_hid_state_t *hid,
    bool macro_active, uint8_t macro_run, uint8_t *output,
    size_t capacity, size_t *size)
{
    (void)hid;
    assert(capacity >= 3);
    output[0] = kind == WEBRTC_HIDRPC_STATE_KEYBOARD_MACRO ? 0x34 : 0x32;
    output[1] = macro_active;
    output[2] = macro_run;
    *size = 3;
    return true;
}
typedef enum { CHANNEL_OPEN, CHANNEL_FULL, CHANNEL_QUEUES } channel_t;
static channel_t channel;
static uint8_t delivered[64][2];
static unsigned delivered_count, attempts;
static bool data_channel_send_numbered(transport_ctx_t *ctx, uint16_t stream_id,
                                       int type, const uint8_t *data,
                                       size_t size, uint32_t *queued_number)
{
    (void)type;
    assert(!lock_depth && size == 3 && stream_id == HID_STREAM);
    *queued_number = 0;
    if (data[0] != 0x34) {
        return true;
    }
    ++attempts;
    if (channel == CHANNEL_FULL) {
        return false;
    }
    if (channel == CHANNEL_QUEUES) {
        data_channel_queue_t *queue = &ctx->send_queue;
        queue->waiting[queue->count++] = ++queue->queued;
        *queued_number = queue->queued;
        delivered[delivered_count][0] = 0xff;
        delivered[delivered_count][1] = (uint8_t)queue->queued;
        ++delivered_count;
        return true;
    }
    delivered[delivered_count][0] = data[1];
    delivered[delivered_count][1] = data[2];
    ++delivered_count;
    return true;
}
'''.replace('/* STATS */', ' '.join('uint64_t ' + f + ';' for f in stat_fields)) + functions + r'''
static transport_ctx_t s_ctx;
static void reset(void)
{
    s_ctx = (transport_ctx_t){ .hidrpc_data_channel_stream_id = HID_STREAM,
                               .hidrpc_macro_observed_valid = true };
    delivered_count = attempts = 0;
    channel = CHANNEL_OPEN;
}
static void push(bool active, uint8_t run)
{
    s_ctx.hidrpc_macro_events[s_ctx.hidrpc_macro_events_read %
                              JETKVM_HID_INPUT_MACRO_EVENT_COUNT] =
        (jetkvm_hid_input_macro_event_t){ .active = active, .run = run };
    s_ctx.hidrpc_macro_events_read++;
    queue_hidrpc_state_locked(&s_ctx, WEBRTC_HIDRPC_STATE_MASK(
        WEBRTC_HIDRPC_STATE_KEYBOARD_MACRO));
}
static void pump(unsigned rounds, int64_t *now_us)
{
    for (unsigned i = 0; i < rounds; ++i) {
        send_one_pending_hidrpc_state(&s_ctx, *now_us);
        *now_us += JETKVM_HIDRPC_STATE_RETRY_US;
    }
}
static uint32_t lose_head(void)
{
    data_channel_queue_t *queue = &s_ctx.send_queue;
    uint32_t number = queue->waiting[0];
    memmove(queue->waiting, queue->waiting + 1,
            --queue->count * sizeof(queue->waiting[0]));
    ++lock_depth;
    uint32_t last = macro_event_lost_locked(&s_ctx, HID_STREAM, number);
    --lock_depth;
    unsigned kept = 0;
    for (unsigned i = 0; i < queue->count; ++i) {
        if (queue->waiting[i] > last) {
            queue->waiting[kept++] = queue->waiting[i];
        }
    }
    queue->count = kept;
    return last;
}
static void expect(unsigned from, const uint8_t (*events)[2], unsigned count)
{
    if (delivered_count != from + count) {
        fprintf(stderr, "delivered %u, expected %u\n", delivered_count,
                from + count);
    }
    assert(delivered_count == from + count);
    for (unsigned i = 0; i < count; ++i) {
        assert(delivered[from + i][0] == events[i][0]);
        assert(delivered[from + i][1] == events[i][1]);
    }
}
int main(void)
{
    int64_t now_us = 1000;

    reset();
    push(true, 7);
    push(false, 7);
    channel = CHANNEL_FULL;
    pump(3U * JETKVM_HIDRPC_STATE_MAX_RETRIES, &now_us);
    assert(attempts == 3U * JETKVM_HIDRPC_STATE_MAX_RETRIES);
    assert(delivered_count == 0 && s_ctx.hidrpc_state_pending_mask != 0);
    assert(s_ctx.stats.hidrpc_state_notifications_dropped == 0);
    channel = CHANNEL_OPEN;
    pump(4, &now_us);
    expect(0, (const uint8_t[][2]){ { 1, 7 }, { 0, 7 } }, 2);
    assert(s_ctx.hidrpc_state_pending_mask == 0);
    channel = CHANNEL_FULL;
    queue_hidrpc_state_locked(&s_ctx, WEBRTC_HIDRPC_STATE_MASK(
        WEBRTC_HIDRPC_STATE_KEYBOARD_MACRO));
    pump(JETKVM_HIDRPC_STATE_MAX_RETRIES, &now_us);
    assert(s_ctx.hidrpc_state_pending_mask == 0);
    assert(s_ctx.stats.hidrpc_state_notifications_dropped == 1);

    reset();
    push(true, 8);
    push(false, 8);
    push(true, 9);
    channel = CHANNEL_QUEUES;
    pump(4, &now_us);
    expect(0, (const uint8_t[][2]){ { 0xff, 1 }, { 0xff, 2 }, { 0xff, 3 } }, 3);
    assert(s_ctx.hidrpc_macro_events_accepted == 0);
    assert(lose_head() == 3);
    assert(s_ctx.send_queue.count == 0);
    channel = CHANNEL_OPEN;
    pump(8, &now_us);
    expect(3, (const uint8_t[][2]){ { 1, 8 }, { 0, 8 }, { 1, 9 } }, 3);
    pump(1, &now_us);
    assert(s_ctx.hidrpc_macro_events_accepted == 3);

    reset();
    push(true, 10);
    push(false, 10);
    channel = CHANNEL_QUEUES;
    pump(3, &now_us);
    assert(s_ctx.send_queue.count == 2);
    s_ctx.send_queue.waiting[0] = s_ctx.send_queue.waiting[1];
    s_ctx.send_queue.count = 1;
    pump(1, &now_us);
    assert(s_ctx.hidrpc_macro_events_accepted == 1);
    assert(lose_head() == 2);
    channel = CHANNEL_OPEN;
    pump(8, &now_us);
    expect(2, (const uint8_t[][2]){ { 0, 10 } }, 1);

    assert(!lock_depth);
    puts("keyboard macro reports: once and in order, kept while the channel is full, sent again when lost: OK");
}
'''
with tempfile.TemporaryDirectory(prefix='webrtc-macro-events-') as directory:
    path = Path(directory)
    (path / 'test.c').write_text(program)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
