#!/usr/bin/env python3
"""Exercise production collection with provider and allocation failures."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[4]
source = (root / 'components/webrtc_transport/diagnostics.c').read_text()
collect = source[source.index('static bool add_numbers('):source.index('static bool send_chunk')]
# Stub only the external provider structures; compile the actual collector.
video_fields = sorted(set(re.findall(r'video->(\w+)', collect)))
usb_fields = sorted(set(re.findall(r'usb\.(\w+)', collect)))
network_fields = sorted(set(re.findall(r'network\.(\w+)', collect)))
network_bools = {'up', 'online', 'dhcp'}
header = (root / 'components/webrtc_transport/include/webrtc_transport.h').read_text()
receiver_type = re.search(r'typedef struct \{(?:(?!typedef struct).)*?\} webrtc_transport_hdmi_receiver_t;',
                          header, re.S)[0]
prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include <math.h>
#include "jetkvm_ethernet_selftest.h"
#include "jetkvm_ethernet_stats.h"
#define ESP_OK 0
#define JETKVM_DEVICE_ID_CAPACITY 32
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_SPIRAM 4
#define MALLOC_CAP_DMA 8
static unsigned allocations, failure, live;
static int provider_error;
static void *allocate(size_t size) {
    if (++allocations == failure) return NULL;
    void *p = malloc(size); if (p) ++live; return p;
}
static void release(void *p) { if (p) { assert(live); --live; free(p); } }
#define jetkvm_memory_policy_control_alloc allocate
#define jetkvm_memory_policy_control_free release
'''
prefix += 'typedef struct { double ' + ','.join(video_fields) + '; } webrtc_transport_stats_t;\n'
prefix += 'typedef struct { double ' + ','.join(usb_fields) + '; } jetkvm_usb_service_snapshot_t;\n'
prefix += 'typedef struct {' + ''.join(('int '+f+';' if f in network_bools else 'char '+f+'[64];') for f in network_fields) + '} jetkvm_network_state_t;\n'
prefix += receiver_type + '\n'
prefix += r'''
typedef struct { char project_name[32], version[32], idf_ver[32], date[32], time[32]; unsigned char app_elf_sha256[32]; } esp_app_desc_t;
static int webrtc_transport_get_stats_detailed(webrtc_transport_stats_t *s) { memset(s, 0, sizeof(*s)); return provider_error == 1; }
static webrtc_transport_hdmi_receiver_t hdmi_receiver = {.bridge_setups = 1};
static bool webrtc_transport_get_hdmi_receiver(webrtc_transport_hdmi_receiver_t *r) { *r = hdmi_receiver; return provider_error != 4; }
static int jetkvm_usb_service_get_snapshot(jetkvm_usb_service_snapshot_t *s) { memset(s, 0, sizeof(*s)); return provider_error == 2; }
static int jetkvm_device_state_get_id(char *s, size_t n) { snprintf(s, n, "test-device"); return provider_error == 3; }
static void jetkvm_network_snapshot(jetkvm_network_state_t *s) { memset(s, 0, sizeof(*s)); }
static const esp_app_desc_t *esp_app_get_description(void) { static const esp_app_desc_t a = {.project_name="jetkvm-mini"}; return &a; }
static int64_t esp_timer_get_time(void) { return 5000000; }
static int esp_reset_reason(void) { return 1; }
static size_t heap_caps_get_free_size(int caps) { (void)caps; return 1000; }
static size_t heap_caps_get_minimum_free_size(int caps) { (void)caps; return 500; }
static jetkvm_ethernet_receive_t ethernet;
static size_t heap_caps_get_largest_free_block(int caps) { return caps == MALLOC_CAP_SPIRAM ? 900 : 600; }
void jetkvm_ethernet_read_phy(jetkvm_ethernet_phy_t *phy) {
    static const uint8_t addresses[] = {0, 1, 2, 3, 4, 5, 6, 20, 30};
    static const uint16_t values[] = {0x3100, 0x786D, 0x0243, 0x0C54, 0x05E1, 0, 1, 16, 0x0106};
    for (size_t i = 0; i < JETKVM_ETHERNET_PHY_REGISTERS; i++)
        phy->registers[i] = (jetkvm_ethernet_phy_register_t){addresses[i], addresses[i] != 5, values[i]};
}
void jetkvm_ethernet_receive_snapshot(jetkvm_ethernet_receive_t *r) { *r = ethernet; }
const uint16_t jetkvm_selftest_sizes[JETKVM_SELFTEST_SIZES] = {64, 128, 256, 512, 768, 1024, 1280, 1514};
const uint8_t jetkvm_selftest_speeds[JETKVM_SELFTEST_SPEEDS] = {100, 10};
static jetkvm_selftest_result_t selftest;
void jetkvm_ethernet_selftest_snapshot(jetkvm_selftest_result_t *r) { *r = selftest; }
void jetkvm_ethernet_rx_stats_snapshot(jetkvm_ethernet_rx_stats_t *s) {
    *s = (jetkvm_ethernet_rx_stats_t){.netif_input_calls = 40, .pbuf_allocation_failures = 1, .tcpip_enqueue_failures = 2};
}
'''
main = r'''
int main(void) {
    cJSON_Hooks hooks = {allocate, release}; cJSON_InitHooks(&hooks);
    cJSON *result = collect(); assert(result);
    assert(cJSON_GetObjectItemCaseSensitive(result, "firmware"));
    char *json = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(result, "hdmiBridge"));
    assert(strcmp(json, "{\"setups\":1,\"faultResets\":0,\"lastFault\":null}") == 0);
    cJSON_free(json);
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(result, "ethernet")));
    cJSON_Delete(result);
    ethernet = (jetkvm_ethernet_receive_t) {
        .installed = true, .link_up = true, .link_speed_mbps = 100, .link_full_duplex = true, .link_ups = 2, .link_limit10 = true,
        .lengths = {30, 1, 2, 3, 4, 5}, .missed_no_descriptor = 6, .fifo_overflows = 7, .hw_feature = 0x800,
        .mmc = true, .mmc_frames = 50, .mmc_crc_errors = 8, .mmc_alignment_errors = 9, .mmc_runt_frames = 10,
        .mmc_jabber_frames = 11, .mmc_undersize_frames = 12, .mmc_oversize_frames = 13, .mmc_length_errors = 14,
        .mmc_fifo_overflows = 15, .mmc_watchdog_errors = 16, .mmc_receive_errors = 17,
        .mmc_lengths = {18, 19, 20, 21, 22, 23}, .error_frames = 24, .crc_errors = 25, .receive_errors = 26,
        .overflow_errors = 27, .descriptor_errors = 28, .watchdog_timeouts = 29, .late_collisions = 31,
        .dribble_errors = 32, .last_error_status = 0x80000302, .last_error_length = 646,
        .no_buffer_drops = 33, .truncated_frames = 34, .copy_errors = 35};
    result = collect(); assert(result);
    json = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(result, "ethernet"));
    assert(strcmp(json,
        "{\"link\":{\"up\":true,\"speedMbps\":100,\"fullDuplex\":true,\"ups\":2,\"limit10\":true},"
        "\"mac\":{\"missedNoDescriptor\":6,\"fifoOverflows\":7,\"hwFeature\":2048,"
        "\"mmc\":{\"frames\":50,\"crcErrors\":8,\"alignmentErrors\":9,\"runtFrames\":10,\"jabberFrames\":11,"
        "\"undersizeFrames\":12,\"oversizeFrames\":13,\"lengthErrors\":14,\"fifoOverflows\":15,"
        "\"watchdogErrors\":16,\"receiveErrors\":17,"
        "\"lengths\":{\"64\":18,\"127\":19,\"255\":20,\"511\":21,\"1023\":22,\"max\":23}}},"
        "\"driver\":{\"passedUp\":40,\"errorFrames\":24,\"crcErrors\":25,\"receiveErrors\":26,"
        "\"overflowErrors\":27,\"descriptorErrors\":28,\"watchdogTimeouts\":29,\"lateCollisions\":31,"
        "\"dribbleErrors\":32,\"lastErrorStatus\":2147484418,\"lastErrorLength\":646,\"noBuffer\":33,"
        "\"truncated\":34,\"copyErrors\":35},"
        "\"stack\":{\"pbufFailures\":1,\"queueFull\":2},"
        "\"lengths\":{\"128\":30,\"256\":1,\"512\":2,\"768\":3,\"1024\":4,\"max\":5},"
        "\"loopback\":null,\"clock\":null,"
        "\"phy\":{\"registers\":{\"0\":12544,\"1\":30829,\"2\":579,\"3\":3156,\"4\":1505,\"5\":null,"
        "\"6\":1,\"20\":16,\"30\":262},"
        "\"advertised\":{\"10half\":true,\"10full\":true,\"100half\":true,\"100full\":true,\"100t4\":false,"
        "\"pause\":true,\"asymmetricPause\":false},\"partner\":null},"
        "\"heap\":{\"internalLargest\":600,\"dmaFree\":1000,\"dmaLargest\":600,\"psramLargest\":900}}") == 0);
    cJSON_free(json); cJSON_Delete(result);
    selftest = (jetkvm_selftest_result_t) {
        .state = JETKVM_SELFTEST_DONE, .runs = 2, .finished_uptime_s = 321, .ptp_skew_ppm = 500, .other_frames = 7,
        .attempts = {1, 3},
        .clock = {{.samples = 32, .ppm = 812.34, .spread_ppm = 15.06, .overhead_bytes = 24.004}, {.samples = 0}}};
    selftest.counts[1][4] = (jetkvm_selftest_count_t){.sent = 256, .intact = 200, .crc_errors = 30,
        .other_errors = 4, .wrong_content = 2, .missing = 20};
    result = collect(); assert(result);
    cJSON *selftest_ethernet = cJSON_GetObjectItemCaseSensitive(result, "ethernet");
    json = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(selftest_ethernet, "clock"));
    assert(strcmp(json, "{\"method\":\"rxTimestampSpacingInPhyLoopback\",\"referenceHz\":50000000,"
                        "\"hz\":50040617,\"samples\":32,\"ppm\":812.3,\"spreadPpm\":15.1,\"overheadBytes\":24,"
                        "\"ptpSkewPpm\":500,"
                        "\"at10\":{\"samples\":0,\"ppm\":null,\"spreadPpm\":null,\"overheadBytes\":null}}") == 0);
    cJSON_free(json);
    cJSON *loopback = cJSON_GetObjectItemCaseSensitive(selftest_ethernet, "loopback");
    json = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(loopback, "10"), "768"));
    assert(strcmp(json, "{\"sent\":256,\"intact\":200,\"crcErrors\":30,\"otherErrors\":4,"
                        "\"wrongContent\":2,\"missing\":20}") == 0);
    cJSON_free(json);
    json = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(loopback, "100"), "768"));
    assert(strcmp(json, "{\"sent\":0,\"intact\":0,\"crcErrors\":0,\"otherErrors\":0,"
                        "\"wrongContent\":0,\"missing\":0}") == 0);
    cJSON_free(json);
    assert(strcmp(cJSON_GetObjectItemCaseSensitive(loopback, "state")->valuestring, "done") == 0);
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(loopback, "error")));
    assert(cJSON_GetObjectItemCaseSensitive(loopback, "runs")->valueint == 2);
    assert(cJSON_GetObjectItemCaseSensitive(loopback, "otherFrames")->valueint == 7);
    json = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(loopback, "attempts"));
    assert(strcmp(json, "{\"100\":1,\"10\":3}") == 0);
    cJSON_free(json);
    assert(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(loopback, "100")) == JETKVM_SELFTEST_SIZES);
    cJSON_Delete(result);
    hdmi_receiver = (webrtc_transport_hdmi_receiver_t) {
        .bridge_setups = 3, .bridge_fault_resets = 6, .bridge_fault_seen = true,
        .bridge_fault_reason = "no answer", .bridge_fault_error = "ESP_ERR_TIMEOUT",
        .bridge_fault_uptime_ms = 202999, .bridge_fault_age_ms = 28000};
    allocations = 0; result = collect(); assert(result);
    unsigned count = allocations;
    json = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(result, "hdmiBridge"));
    assert(strcmp(json, "{\"setups\":3,\"faultResets\":6,\"lastFault\":"
                        "{\"reason\":\"no answer\",\"error\":\"ESP_ERR_TIMEOUT\",\"uptimeSeconds\":202}}") == 0);
    cJSON_free(json); cJSON_Delete(result); assert(!live);
    for (failure = 1; failure <= count; ++failure) {
        allocations = 0; result = collect(); assert(!result); assert(!live);
    }
    failure = 0;
    for (provider_error = 1; provider_error <= 4; ++provider_error) {
        result = collect(); assert(!result); assert(!live);
    }
    puts("Collection hdmiBridge, ethernet, loopback and clock, provider failures and every allocation failure: PASS");
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / 'test.c').write_text(prefix + collect + main)
    cjson = root / 'managed_components/espressif__cjson/cJSON'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I'+str(cjson), '-I'+str(root/'components/jetkvm_ethernet_stats/include'),
                    '-I'+str(root/'components/jetkvm_ethernet_stats/tests/compat'), str(path/'test.c'), str(cjson/'cJSON.c'), '-lm', '-o', str(path/'test')], check=True)
    subprocess.run([str(path/'test')], check=True)
