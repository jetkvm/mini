#!/usr/bin/env python3
"""Exercise production collection with provider and allocation failures."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[4]
source = (root / 'components/webrtc_transport/diagnostics.c').read_text()
collect = source[source.index('static cJSON *collect(void)'):source.index('static bool send_chunk')]
renderer = (root / 'components/webrtc_transport/webrtc_stats_json.c').read_text()
recovery_start = renderer.index('bool webrtc_stats_json_add_hdmi_recovery(')
recovery = renderer[recovery_start:renderer.index('/* "hdmiReceiver": a part', recovery_start)]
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
#define ESP_OK 0
#define JETKVM_DEVICE_ID_CAPACITY 32
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_SPIRAM 4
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
'''
main = r'''
int main(void) {
    cJSON_Hooks hooks = {allocate, release}; cJSON_InitHooks(&hooks);
    cJSON *result = collect(); assert(result);
    assert(cJSON_GetObjectItemCaseSensitive(result, "firmware"));
    char *json = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(result, "hdmiBridge"));
    assert(strcmp(json, "{\"setups\":1,\"faultResets\":0,\"lastFault\":null,"
                        "\"recovery\":{\"hpdPulses\":0,\"phyResets\":0,\"bridgeSetups\":0,\"manualSetups\":0,\"i2cFailures\":0,\"retry\":{\"armed\":false,\"pulses\":0,\"steps\":0,\"pulsesSpent\":false},\"signalAfter\":null},\"statusChanges\":{\"count\":0,\"last\":[]},\"registers\":null}") == 0);
    cJSON_free(json); cJSON_Delete(result);
    hdmi_receiver = (webrtc_transport_hdmi_receiver_t) {
        .bridge_setups = 3, .bridge_fault_resets = 6, .bridge_fault_seen = true,
        .bridge_fault_reason = "no answer", .bridge_fault_error = "ESP_ERR_TIMEOUT",
        .bridge_fault_uptime_ms = 202999, .bridge_fault_age_ms = 28000,
        .hpd_pulses = 5, .phy_resets = 2, .recovery_setups = 1, .i2c_failures = 4,
        .retry_armed = true, .retry_pulses = 5, .retry_steps = 3, .retry_pulses_spent = true,
        .status_change_count = 1, .status_change_len = 1, .status_changes = {{0x09, 12000}},
        .register_count = 1, .register_names = (const char *const[]){"SYS_STATUS"},
        .registers = {0x09}, .registers_age_ms = 300};
    allocations = 0; result = collect(); assert(result);
    unsigned count = allocations;
    json = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(result, "hdmiBridge"));
    assert(strcmp(json, "{\"setups\":3,\"faultResets\":6,\"lastFault\":"
                        "{\"reason\":\"no answer\",\"error\":\"ESP_ERR_TIMEOUT\",\"uptimeSeconds\":202},"
                        "\"recovery\":{\"hpdPulses\":5,\"phyResets\":2,\"bridgeSetups\":1,"
                        "\"manualSetups\":0,\"i2cFailures\":4,\"retry\":{\"armed\":true,"
                        "\"pulses\":5,\"steps\":3,\"pulsesSpent\":true},\"signalAfter\":null},"
                        "\"statusChanges\":{\"count\":1,\"last\":[{\"sysStatus\":9,\"uptimeMs\":12000}]},"
                        "\"registers\":{\"ageMs\":300,\"values\":{\"SYS_STATUS\":9}}}") == 0);
    cJSON_free(json); cJSON_Delete(result); assert(!live);
    for (failure = 1; failure <= count; ++failure) {
        allocations = 0; result = collect(); assert(!result); assert(!live);
    }
    failure = 0;
    for (provider_error = 1; provider_error <= 4; ++provider_error) {
        result = collect(); assert(!result); assert(!live);
    }
    puts("Collection hdmiBridge, provider failures and every allocation failure: PASS");
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / 'test.c').write_text(prefix + recovery + collect + main)
    cjson = root / 'managed_components/espressif__cjson/cJSON'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I'+str(cjson), str(path/'test.c'), str(cjson/'cJSON.c'), '-lm', '-o', str(path/'test')], check=True)
    subprocess.run([str(path/'test')], check=True)
