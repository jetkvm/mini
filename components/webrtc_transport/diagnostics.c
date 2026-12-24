#include "diagnostics.h"
#include "diagnostics_zip.h"
#include "cJSON.h"
#include "driver/temperature_sensor.h"
#include "soc/soc_caps.h"
#include <stdatomic.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "jetkvm_device_state.h"
#include "jetkvm_ethernet_probe.h"
#include "jetkvm_ethernet_selftest.h"
#include "jetkvm_ethernet_stats.h"
#include "jetkvm_hid_input.h"
#include "jetkvm_memory_policy.h"
#include "jetkvm_network_settings.h"
#include "jetkvm_usb_service.h"
#include "webrtc_transport.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool chip_temperature(float *celsius);

static bool add_numbers(cJSON *object, const char *const *keys, const uint32_t *values, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (!cJSON_AddNumberToObject(object, keys[i], values[i])) return false;
    }
    return true;
}

/* Registers 4 and 5 of IEEE 802.3 clause 22: technology ability bits 5 to 11. */
static bool add_abilities(cJSON *phy, const char *key, const jetkvm_ethernet_phy_register_t *reg)
{
    if (!reg->valid) return cJSON_AddNullToObject(phy, key) != NULL;
    static const char *const names[] = {
        "10half", "10full", "100half", "100full", "100t4", "pause", "asymmetricPause"};
    cJSON *abilities = cJSON_AddObjectToObject(phy, key);
    if (!abilities) return false;
    for (size_t bit = 0; bit < sizeof(names) / sizeof(names[0]); bit++) {
        if (!cJSON_AddBoolToObject(abilities, names[bit], (reg->value >> (5 + bit)) & 1U)) return false;
    }
    return true;
}

static bool add_phy(cJSON *ethernet)
{
    jetkvm_ethernet_phy_t phy;
    jetkvm_ethernet_read_phy(&phy);
    cJSON *object = cJSON_AddObjectToObject(ethernet, "phy");
    cJSON *registers = object ? cJSON_AddObjectToObject(object, "registers") : NULL;
    if (!registers) return false;
    const jetkvm_ethernet_phy_register_t *advertised = NULL, *partner = NULL;
    for (size_t i = 0; i < JETKVM_ETHERNET_PHY_REGISTERS; i++) {
        const jetkvm_ethernet_phy_register_t *reg = &phy.registers[i];
        char key[4];
        snprintf(key, sizeof(key), "%u", reg->address);
        if (!(reg->valid ? cJSON_AddNumberToObject(registers, key, reg->value)
                         : cJSON_AddNullToObject(registers, key))) return false;
        if (reg->address == 4) advertised = reg;
        if (reg->address == 5) partner = reg;
    }
    if (!advertised || !partner || !add_abilities(object, "advertised", advertised) ||
        !add_abilities(object, "partner", partner)) return false;
    if (!(phy.status_again.valid ? cJSON_AddNumberToObject(object, "statusAgain", phy.status_again.value)
                                 : cJSON_AddNullToObject(object, "statusAgain"))) return false;
    cJSON *paged = cJSON_AddObjectToObject(object, "paged");
    if (!paged) return false;
    const jetkvm_ethernet_phy_paged_t *enable = NULL, *crc = NULL, *packets = NULL, *symbols = NULL;
    for (size_t i = 0; i < JETKVM_ETHERNET_PHY_PAGED; i++) {
        const jetkvm_ethernet_phy_paged_t *reg = &phy.paged[i];
        char key[12];
        snprintf(key, sizeof(key), "p%ur%u", reg->page, reg->address);
        if (!(reg->valid ? cJSON_AddNumberToObject(paged, key, reg->value)
                         : cJSON_AddNullToObject(paged, key))) return false;
        if (reg->page == 1 && reg->address == 17) enable = reg;
        if (reg->page == 1 && reg->address == 18) crc = reg;
        if (reg->page == 2 && reg->address == 18) packets = reg;
        if (reg->page == 11 && reg->address == 18) symbols = reg;
    }
    cJSON *counters = cJSON_AddObjectToObject(object, "counters");
    if (!counters || !enable || !crc || !packets || !symbols) return false;
    const jetkvm_ethernet_phy_paged_t *values[] = {crc, packets, symbols};
    static const char *const keys[] = {"crcErrors", "packets", "symbolErrors"};
    if (!(enable->valid ? cJSON_AddBoolToObject(counters, "enabled", (enable->value >> 13) & 1U)
                        : cJSON_AddNullToObject(counters, "enabled"))) return false;
    for (size_t i = 0; i < 3; i++) {
        if (!(values[i]->valid ? cJSON_AddNumberToObject(counters, keys[i], values[i]->value)
                               : cJSON_AddNullToObject(counters, keys[i]))) return false;
    }
    return true;
}

static bool add_count_array(cJSON *object, const char *key, const uint32_t *values, size_t count,
                            const char *const *names)
{
    cJSON *child = cJSON_AddObjectToObject(object, key);
    return child && add_numbers(child, names, values, count);
}

static bool add_probe(cJSON *ethernet)
{
    jetkvm_probe_stats_t *stats = jetkvm_memory_policy_control_alloc(sizeof(*stats));
    if (!stats) return false;
    jetkvm_ethernet_probe_snapshot(stats, false);
    char pattern[2 * JETKVM_PROBE_PATTERN_LENGTH + 1];
    for (size_t i = 0; i < JETKVM_PROBE_PATTERN_LENGTH; i++) {
        snprintf(pattern + 2 * i, 3, "%02x", jetkvm_probe_pattern[i]);
    }
    static const char *const length_names[] = {"128", "256", "512", "768", "1024", "max"};
    static const char *const delta_names[] = {"-4", "-3", "-2", "-1", "0", "1", "2", "3", "4", "other", "unknown"};
    static const char *const offset_names[] = {
        "0", "128", "256", "384", "512", "640", "768", "896", "1024", "1152", "1280", "1408"};
    static const char *const shift_names[] = {
        "-8", "-7", "-6", "-5", "-4", "-3", "-2", "-1", "none", "1", "2", "3", "4", "5", "6", "7", "8"};
    static const char *const bit_names[] = {"1", "2", "3to8", "more"};
    static const char *const kind_names[] = {"notProbe", "payloadIntact", "shifted", "tooLate", "bitErrors"};
    cJSON *probe = cJSON_AddObjectToObject(ethernet, "probe");
    cJSON *recent = NULL;
    bool ok = probe && cJSON_AddStringToObject(probe, "pattern", pattern) &&
              cJSON_AddNumberToObject(probe, "good", stats->good) &&
              cJSON_AddNumberToObject(probe, "damaged", stats->damaged) &&
              cJSON_AddNumberToObject(probe, "unrecognized", stats->unrecognized) &&
              add_count_array(probe, "errorLengths", stats->error_lengths, JETKVM_PROBE_LENGTH_BINS, length_names) &&
              add_count_array(probe, "lengthDelta", stats->length_delta, 11, delta_names) &&
              add_count_array(probe, "firstWrong", stats->first_wrong, JETKVM_PROBE_OFFSET_BINS, offset_names) &&
              add_count_array(probe, "shiftBits", stats->shift, 2 * JETKVM_PROBE_MAX_SHIFT + 1, shift_names) &&
              cJSON_AddNumberToObject(probe, "tooLate", stats->too_late) &&
              cJSON_AddNumberToObject(probe, "payloadIntact", stats->payload_intact) &&
              add_count_array(probe, "wrongBits", stats->wrong_bits, 4, bit_names) &&
              (recent = cJSON_AddArrayToObject(probe, "recent")) != NULL;
    const uint32_t shown = stats->recent_count < JETKVM_PROBE_RECENT ? stats->recent_count : JETKVM_PROBE_RECENT;
    for (uint32_t i = 0; ok && i < shown; i++) {
        const jetkvm_probe_record_t *r = &stats->recent[(stats->recent_count - shown + i) % JETKVM_PROBE_RECENT];
        cJSON *item = cJSON_CreateObject();
        if (!item || !cJSON_AddItemToArray(recent, item)) {
            cJSON_Delete(item);
            ok = false;
            break;
        }
        ok = cJSON_AddNumberToObject(item, "length", r->length) &&
             cJSON_AddNumberToObject(item, "expectedLength", r->expected_length) &&
             cJSON_AddNumberToObject(item, "firstWrong", r->first_wrong) &&
             cJSON_AddNumberToObject(item, "shiftBits", r->shift_bits) &&
             cJSON_AddStringToObject(item, "kind", kind_names[r->kind < 5 ? r->kind : 0]);
    }
    jetkvm_memory_policy_control_free(stats);
    return ok;
}

static bool add_transmit(cJSON *ethernet)
{
    jetkvm_ethernet_transmit_t tx;
    jetkvm_ethernet_transmit_snapshot(&tx);
    cJSON *object = cJSON_AddObjectToObject(ethernet, "transmit");
    static const char *const keys[] = {
        "errorFrames", "underflows", "lateCollisions", "excessiveCollisions", "collisions", "noCarrier",
        "lossOfCarrier", "deferred", "excessiveDeferral", "jabberTimeouts", "flushed"};
    const uint32_t values[] = {
        tx.error_frames, tx.underflows, tx.late_collisions, tx.excessive_collisions, tx.collisions,
        tx.no_carrier, tx.loss_of_carrier, tx.deferred, tx.excessive_deferral, tx.jabber_timeouts, tx.flushed};
    return object && add_numbers(object, keys, values, 11);
}

static bool add_link_events(cJSON *ethernet)
{
    jetkvm_ethernet_link_log_t *log = jetkvm_memory_policy_control_alloc(sizeof(*log));
    cJSON *object = log ? cJSON_AddObjectToObject(ethernet, "linkEvents") : NULL;
    cJSON *events = object ? cJSON_AddArrayToObject(object, "events") : NULL;
    bool ok = events != NULL;
    if (ok) {
        jetkvm_ethernet_link_log_snapshot(log);
        ok = cJSON_AddNumberToObject(object, "total", log->total) != NULL;
    }
    for (size_t i = 0; ok && i < log->count; i++) {
        const jetkvm_ethernet_link_event_t *e = &log->events[i];
        cJSON *item = cJSON_CreateObject();
        if (!item || !cJSON_AddItemToArray(events, item)) {
            cJSON_Delete(item);
            ok = false;
            break;
        }
        ok = cJSON_AddNumberToObject(item, "uptimeMs", e->uptime_ms) && cJSON_AddBoolToObject(item, "up", e->up) &&
             cJSON_AddNumberToObject(item, "speedMbps", e->speed_mbps) &&
             cJSON_AddBoolToObject(item, "fullDuplex", e->full_duplex) &&
             cJSON_AddBoolToObject(item, "duringTest", e->during_test);
        if (!ok) break;
        if (!e->registers_valid) {
            ok = cJSON_AddNullToObject(item, "registers") != NULL;
            continue;
        }
        cJSON *regs = cJSON_AddObjectToObject(item, "registers");
        static const char *const keys[] = {"bmcr", "bmsr", "advertised", "partner", "expansion", "monitor"};
        const uint32_t values[] = {e->bmcr, e->bmsr, e->advertised, e->partner, e->expansion, e->monitor};
        ok = regs && add_numbers(regs, keys, values, 6);
    }
    jetkvm_memory_policy_control_free(log);
    return ok;
}

static bool add_heap(cJSON *ethernet)
{
    static const char *const keys[] = {"internalLargest", "dmaFree", "dmaLargest", "psramLargest"};
    const uint32_t values[] = {
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
        heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)};
    cJSON *heap = cJSON_AddObjectToObject(ethernet, "heap");
    return heap && add_numbers(heap, keys, values, 4);
}

static bool add_clock_values(cJSON *object, const jetkvm_selftest_clock_t *clock)
{
    if (!cJSON_AddNumberToObject(object, "samples", clock->samples)) return false;
    if (clock->samples == 0) {
        return cJSON_AddNullToObject(object, "ppm") && cJSON_AddNullToObject(object, "spreadPpm") &&
               cJSON_AddNullToObject(object, "overheadBytes");
    }
    return cJSON_AddNumberToObject(object, "ppm", round(clock->ppm * 10) / 10) &&
           cJSON_AddNumberToObject(object, "spreadPpm", round(clock->spread_ppm * 10) / 10) &&
           cJSON_AddNumberToObject(object, "overheadBytes", round(clock->overhead_bytes * 100) / 100);
}

static bool add_selftest(cJSON *ethernet)
{
    jetkvm_selftest_result_t test;
    jetkvm_ethernet_selftest_snapshot(&test);
    if (test.state == JETKVM_SELFTEST_NOT_RUN) {
        return cJSON_AddNullToObject(ethernet, "loopback") && cJSON_AddNullToObject(ethernet, "clock");
    }
    static const char *const states[] = {"notRun", "running", "done", "failed"};
    cJSON *loopback = cJSON_AddObjectToObject(ethernet, "loopback");
    if (!loopback || !cJSON_AddStringToObject(loopback, "state", states[test.state]) ||
        !(test.error ? cJSON_AddStringToObject(loopback, "error", test.error)
                     : cJSON_AddNullToObject(loopback, "error")) ||
        !cJSON_AddNumberToObject(loopback, "runs", test.runs) ||
        !cJSON_AddNumberToObject(loopback, "finishedUptimeSeconds", test.finished_uptime_s) ||
        !cJSON_AddNumberToObject(loopback, "otherFrames", test.other_frames)) return false;
    static const char *const count_keys[] = {
        "sent", "intact", "crcErrors", "otherErrors", "wrongContent", "missing"};
    cJSON *attempts = cJSON_AddObjectToObject(loopback, "attempts");
    if (!attempts) return false;
    for (size_t i = 0; i < JETKVM_SELFTEST_SPEEDS; i++) {
        char key[8];
        snprintf(key, sizeof(key), "%u", jetkvm_selftest_speeds[i]);
        if (!cJSON_AddNumberToObject(attempts, key, test.attempts[i])) return false;
    }
    for (size_t i = 0; i < JETKVM_SELFTEST_SPEEDS; i++) {
        char key[8];
        snprintf(key, sizeof(key), "%u", jetkvm_selftest_speeds[i]);
        cJSON *speed = cJSON_AddObjectToObject(loopback, key);
        if (!speed) return false;
        for (size_t s = 0; s < JETKVM_SELFTEST_SIZES; s++) {
            const jetkvm_selftest_count_t *c = &test.counts[i][s];
            const uint32_t values[] = {c->sent, c->intact, c->crc_errors, c->other_errors, c->wrong_content, c->missing};
            snprintf(key, sizeof(key), "%u", jetkvm_selftest_sizes[s]);
            cJSON *size = cJSON_AddObjectToObject(speed, key);
            if (!size || !add_numbers(size, count_keys, values, 6)) return false;
        }
    }
    cJSON *probe_check = cJSON_AddObjectToObject(loopback, "probeCheck");
    if (!probe_check || !cJSON_AddNumberToObject(probe_check, "cases", test.probe_checks) ||
        !cJSON_AddNumberToObject(probe_check, "passed", test.probe_passes) ||
        !(test.probe_checks > test.probe_passes
              ? cJSON_AddNumberToObject(probe_check, "firstFailure", test.probe_first_failure)
              : cJSON_AddNullToObject(probe_check, "firstFailure"))) return false;
    if (!test.collision_checked) {
        if (!cJSON_AddNullToObject(loopback, "collisionCheck")) return false;
    } else {
        cJSON *collision = cJSON_AddObjectToObject(loopback, "collisionCheck");
        static const char *const collision_keys[] = {
            "frames", "errorFrames", "collisions", "lateCollisions", "excessiveCollisions"};
        const uint32_t collision_values[] = {test.collision_frames, test.collision_errors, test.collision_count,
                                             test.collision_late, test.collision_excessive};
        if (!collision || !add_numbers(collision, collision_keys, collision_values, 5)) return false;
    }
    const jetkvm_selftest_clock_t *fast = &test.clock[0];
    cJSON *clock = cJSON_AddObjectToObject(ethernet, "clock");
    if (!clock || !cJSON_AddStringToObject(clock, "method", "rxTimestampSpacingInPhyLoopback") ||
        !cJSON_AddNumberToObject(clock, "referenceHz", 50000000) ||
        !(fast->samples ? cJSON_AddNumberToObject(clock, "hz", round(50e6 * (1 + fast->ppm / 1e6)))
                        : cJSON_AddNullToObject(clock, "hz")) ||
        !add_clock_values(clock, fast) || !cJSON_AddNumberToObject(clock, "ptpSkewPpm", test.ptp_skew_ppm)) return false;
    cJSON *at10 = cJSON_AddObjectToObject(clock, "at10");
    return at10 && add_clock_values(at10, &test.clock[1]);
}

static bool add_ethernet(cJSON *root)
{
    jetkvm_ethernet_receive_t rx;
    jetkvm_ethernet_receive_snapshot(&rx);
    if (!rx.installed) return cJSON_AddNullToObject(root, "ethernet") != NULL;
    jetkvm_ethernet_rx_stats_t stack;
    jetkvm_ethernet_rx_stats_snapshot(&stack);
    cJSON *ethernet = cJSON_AddObjectToObject(root, "ethernet");
    cJSON *link = cJSON_AddObjectToObject(ethernet, "link");
    cJSON *mac = cJSON_AddObjectToObject(ethernet, "mac");
    cJSON *driver = cJSON_AddObjectToObject(ethernet, "driver");
    cJSON *stack_object = cJSON_AddObjectToObject(ethernet, "stack");
    cJSON *lengths = cJSON_AddObjectToObject(ethernet, "lengths");
    if (!link || !mac || !driver || !stack_object || !lengths ||
        !cJSON_AddBoolToObject(link, "up", rx.link_up) ||
        !cJSON_AddNumberToObject(link, "speedMbps", rx.link_speed_mbps) ||
        !cJSON_AddBoolToObject(link, "fullDuplex", rx.link_full_duplex) ||
        !cJSON_AddNumberToObject(link, "ups", rx.link_ups) ||
        !cJSON_AddBoolToObject(link, "limit10", rx.link_limit10)) return false;

    static const char *const mac_keys[] = {"missedNoDescriptor", "fifoOverflows", "hwFeature"};
    const uint32_t mac_values[] = {rx.missed_no_descriptor, rx.fifo_overflows, rx.hw_feature};
    if (!add_numbers(mac, mac_keys, mac_values, 3)) return false;
    if (!rx.mmc) {
        if (!cJSON_AddNullToObject(mac, "mmc")) return false;
    } else {
        cJSON *mmc = cJSON_AddObjectToObject(mac, "mmc");
        static const char *const mmc_keys[] = {
            "frames", "crcErrors", "alignmentErrors", "runtFrames", "jabberFrames", "undersizeFrames",
            "oversizeFrames", "lengthErrors", "fifoOverflows", "watchdogErrors", "receiveErrors"};
        const uint32_t mmc_values[] = {
            rx.mmc_frames, rx.mmc_crc_errors, rx.mmc_alignment_errors, rx.mmc_runt_frames,
            rx.mmc_jabber_frames, rx.mmc_undersize_frames, rx.mmc_oversize_frames, rx.mmc_length_errors,
            rx.mmc_fifo_overflows, rx.mmc_watchdog_errors, rx.mmc_receive_errors};
        static const char *const mmc_length_keys[JETKVM_ETHERNET_MMC_LENGTH_BUCKETS] = {
            "64", "127", "255", "511", "1023", "max"};
        cJSON *mmc_lengths = mmc && add_numbers(mmc, mmc_keys, mmc_values, 11) ?
            cJSON_AddObjectToObject(mmc, "lengths") : NULL;
        if (!mmc_lengths || !add_numbers(mmc_lengths, mmc_length_keys, rx.mmc_lengths,
                         JETKVM_ETHERNET_MMC_LENGTH_BUCKETS)) return false;
    }

    static const char *const driver_keys[] = {
        "passedUp", "errorFrames", "crcErrors", "receiveErrors", "overflowErrors", "descriptorErrors",
        "watchdogTimeouts", "lateCollisions", "dribbleErrors", "lastErrorStatus", "lastErrorLength",
        "noBuffer", "truncated", "copyErrors"};
    const uint32_t driver_values[] = {
        stack.netif_input_calls, rx.error_frames, rx.crc_errors, rx.receive_errors, rx.overflow_errors,
        rx.descriptor_errors, rx.watchdog_timeouts, rx.late_collisions, rx.dribble_errors,
        rx.last_error_status, rx.last_error_length, rx.no_buffer_drops, rx.truncated_frames, rx.copy_errors};
    static const char *const stack_keys[] = {"pbufFailures", "queueFull"};
    const uint32_t stack_values[] = {stack.pbuf_allocation_failures, stack.tcpip_enqueue_failures};
    static const char *const length_keys[JETKVM_ETHERNET_LENGTH_BUCKETS] = {
        "128", "256", "512", "768", "1024", "max"};
    return add_numbers(driver, driver_keys, driver_values, 14) &&
           add_numbers(stack_object, stack_keys, stack_values, 2) &&
           add_numbers(lengths, length_keys, rx.lengths, JETKVM_ETHERNET_LENGTH_BUCKETS) &&
           add_transmit(ethernet) && add_link_events(ethernet) && add_probe(ethernet) &&
           add_selftest(ethernet) && add_phy(ethernet) && add_heap(ethernet);
}

/* Explicit fields only: never dump NVS, configuration blobs, request URLs,
 * raw serial logs, TLS material or cloud credentials into a support bundle. */
static cJSON *collect(void)
{
    cJSON *root = cJSON_CreateObject();
    webrtc_transport_stats_t *video = jetkvm_memory_policy_control_alloc(sizeof(*video));
    jetkvm_usb_service_snapshot_t usb = {0};
    jetkvm_network_state_t network = {0};
    webrtc_transport_hdmi_receiver_t receiver = {0};
    char device_id[JETKVM_DEVICE_ID_CAPACITY] = {0};
    if (!root || !video || webrtc_transport_get_stats_detailed(video) != ESP_OK ||
        !webrtc_transport_get_hdmi_receiver(&receiver) ||
        jetkvm_usb_service_get_snapshot(&usb) != ESP_OK ||
        jetkvm_device_state_get_id(device_id, sizeof(device_id)) != ESP_OK) goto fail;
    jetkvm_network_snapshot(&network);
    const esp_app_desc_t *app = esp_app_get_description();
    char elf_sha[65];
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(app->app_elf_sha256); ++i) {
        elf_sha[2 * i] = hex[app->app_elf_sha256[i] >> 4];
        elf_sha[2 * i + 1] = hex[app->app_elf_sha256[i] & 15];
    }
    elf_sha[64] = '\0';
#define STR(object, key, value) do { if (!cJSON_AddStringToObject(object, key, value)) goto fail; } while (0)
#define NUM(object, key, value) do { if (!cJSON_AddNumberToObject(object, key, value)) goto fail; } while (0)
#define BOOL(object, key, value) do { if (!cJSON_AddBoolToObject(object, key, value)) goto fail; } while (0)
#define OBJ(name) cJSON *name = cJSON_AddObjectToObject(root, #name); if (!name) goto fail
    NUM(root, "schemaVersion", 1);
    STR(root, "deviceId", device_id);
    NUM(root, "uptimeSeconds", esp_timer_get_time() / 1000000);
    NUM(root, "resetReason", esp_reset_reason());
    OBJ(firmware);
    STR(firmware, "project", app->project_name); STR(firmware, "version", app->version);
    STR(firmware, "idfVersion", app->idf_ver); STR(firmware, "elfSha256", elf_sha);
    STR(firmware, "buildDate", app->date); STR(firmware, "buildTime", app->time);
    OBJ(net);
    STR(net, "interface", network.interface_name); STR(net, "hostname", network.hostname);
    STR(net, "mac", network.mac_address); STR(net, "ipv4", network.ipv4_address);
    STR(net, "netmask", network.netmask); STR(net, "gateway", network.gateway);
    STR(net, "dnsMain", network.dns_main); STR(net, "dnsBackup", network.dns_backup);
    STR(net, "dnsFallback", network.dns_fallback);
    BOOL(net, "up", network.up); BOOL(net, "online", network.online); BOOL(net, "dhcp", network.dhcp);
    OBJ(usbState);
    BOOL(usbState, "enabled", usb.driver_enabled); BOOL(usbState, "hidReady", usb.hid_input_ready);
    BOOL(usbState, "transitioning", usb.transitioning || usb.configuration_transitioning);
    NUM(usbState, "lastError", usb.last_error); NUM(usbState, "lastConfigurationError", usb.last_configuration_error);
    NUM(usbState, "transitionFailures", usb.transition_failures);
    NUM(usbState, "configurationFailures", usb.configuration_transaction_failures);
    NUM(usbState, "rollbackFailures", usb.configuration_rollback_failures);
    OBJ(stream);
    BOOL(stream, "ready", video->mode_valid); BOOL(stream, "connected", video->peer_connected);
    NUM(stream, "width", video->width); NUM(stream, "height", video->height); NUM(stream, "fps", video->fps);
    NUM(stream, "refusedWidth", video->refused_width); NUM(stream, "refusedHeight", video->refused_height);
    NUM(stream, "refusedFps", video->refused_fps);
    NUM(stream, "framesSent", video->access_units_sent); NUM(stream, "framesReplaced", video->access_units_replaced);
    NUM(stream, "sendErrors", video->access_units_send_errors);
    NUM(stream, "rtpPackets", video->rtp_packets_sent);
    OBJ(hdmiBridge);
    NUM(hdmiBridge, "setups", receiver.bridge_setups);
    NUM(hdmiBridge, "faultResets", receiver.bridge_fault_resets);
    if (receiver.bridge_fault_seen) {
        cJSON *last_fault = cJSON_AddObjectToObject(hdmiBridge, "lastFault");
        if (!last_fault) goto fail;
        STR(last_fault, "reason", receiver.bridge_fault_reason);
        STR(last_fault, "error", receiver.bridge_fault_error);
        NUM(last_fault, "uptimeSeconds", receiver.bridge_fault_uptime_ms / 1000);
    } else if (!cJSON_AddNullToObject(hdmiBridge, "lastFault")) goto fail;
    if (!add_ethernet(root)) goto fail;
    OBJ(chip);
    float celsius = 0;
    if (chip_temperature(&celsius)) {
        NUM(chip, "temperatureC", round(celsius * 10) / 10);
    } else if (!cJSON_AddNullToObject(chip, "temperatureC")) goto fail;
    OBJ(memory);
    NUM(memory, "internalFree", heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    NUM(memory, "internalMinimum", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    NUM(memory, "psramFree", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    NUM(memory, "psramMinimum", heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    STR(root, "logAvailability", "Serial history and crash dumps are not persisted by this firmware. This bundle contains current state and cumulative error counters.");
    jetkvm_memory_policy_control_free(video);
    return root;
fail:
    jetkvm_memory_policy_control_free(video);
    cJSON_Delete(root);
    return NULL;
#undef STR
#undef NUM
#undef BOOL
#undef OBJ
}

static bool send_chunk(const void *data, size_t size, void *ctx)
{ return httpd_resp_send_chunk(ctx, data, size) == ESP_OK; }

#if SOC_TEMP_SENSOR_SUPPORTED
static bool chip_temperature(float *celsius)
{
    static temperature_sensor_handle_t sensor;
    static atomic_flag claimed = ATOMIC_FLAG_INIT;
    static atomic_bool ready;
    if (!atomic_load(&ready)) {
        if (atomic_flag_test_and_set(&claimed)) return false;
        const temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        if (temperature_sensor_install(&config, &sensor) != ESP_OK) {
            atomic_flag_clear(&claimed);
            return false;
        }
        if (temperature_sensor_enable(sensor) != ESP_OK) {
            (void)temperature_sensor_uninstall(sensor);
            atomic_flag_clear(&claimed);
            return false;
        }
        atomic_store(&ready, true);
    }
    return temperature_sensor_get_celsius(sensor, celsius) == ESP_OK;
}
#else
static bool chip_temperature(float *celsius)
{
    (void)celsius;
    return false;
}
#endif

static esp_err_t send_text(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t ethernet_test_handler(httpd_req_t *req, const char *query)
{
    char value[16] = {0};
    long skew = 0;
    if (httpd_query_key_value(query, "test", value, sizeof(value)) != ESP_OK || strcmp(value, "loopback") != 0) {
        return send_text(req, "400 Bad Request", "Nothing changed. Use ?test=loopback.\n");
    }
    if (httpd_query_key_value(query, "skew", value, sizeof(value)) == ESP_OK) {
        char *end = NULL;
        skew = strtol(value, &end, 10);
        if (end == value || *end != '\0' || skew < -5000 || skew > 5000) {
            return send_text(req, "400 Bad Request", "Nothing changed. skew takes a whole number from -5000 to 5000.\n");
        }
    }
    esp_err_t err = jetkvm_ethernet_selftest_start((int32_t)skew);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        return send_text(req, "404 Not Found", "Nothing changed. This Mini has no Ethernet.\n");
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return send_text(req, "409 Conflict",
                         "Nothing changed. The test runs already, or the Ethernet link is down.\n");
    }
    if (err != ESP_OK) {
        return send_text(req, "500 Internal Server Error", "Nothing changed. The Mini could not start the test.\n");
    }
    return send_text(req, "202 Accepted",
        "The Ethernet test starts in 1 second. The Mini leaves the network for about 30 seconds and then "
        "comes back by itself. After 1 minute, download /diagnostics again: the results are in "
        "ethernet.loopback and ethernet.clock.\n");
}

static esp_err_t ethernet_handler(httpd_req_t *req)
{
    char query[64] = {0}, value[8] = {0};
    int speed = -1;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "test", value, sizeof(value)) != ESP_ERR_NOT_FOUND) {
        return ethernet_test_handler(req, query);
    }
    if (httpd_query_key_value(query, "speed", value, sizeof(value)) == ESP_OK) {
        speed = jetkvm_ethernet_parse_speed(value);
    }
    if (speed < 0) {
        return send_text(req, "400 Bad Request",
                         "Nothing changed. Add ?speed=10 to limit the Ethernet link to 10 Mbit/s, ?speed=auto to undo it, "
                         "or ?test=loopback to test the Ethernet hardware.\n");
    }
    esp_err_t err = jetkvm_ethernet_request_limit(speed == 10);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        return send_text(req, "404 Not Found", "Nothing changed. This Mini has no Ethernet.\n");
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return send_text(req, "409 Conflict", "Nothing changed. The Ethernet test runs now.\n");
    }
    if (err != ESP_OK) {
        return send_text(req, "500 Internal Server Error", "Nothing changed. The Mini could not schedule the change.\n");
    }
    return send_text(req, "200 OK", speed == 10 ?
        "The Ethernet link is limited to 10 Mbit/s until the Mini restarts.\n" :
        "The Ethernet link negotiates its full speed again.\n");
}

static esp_err_t diagnostics_download(httpd_req_t *req)
{
    cJSON *root = collect();
    char *json = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    if (!json) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Diagnostics collection failed");
    static const char readme[] =
        "JetKVM Mini diagnostics\n\n"
        "diagnostics.json contains firmware identity, device ID, network state, USB, video,\n"
        "memory and cumulative error counters. Uptime and reset reason refer to this boot.\n"
        "IP/MAC addresses and the hostname are included for network troubleshooting.\n"
        "Serial history and crash dumps are not persisted and cannot be collected.\n"
        "Passwords, keys, tokens, raw logs and configuration blobs are excluded.\n";
    const diagnostics_zip_entry_t entries[] = {
        {"diagnostics.json", json, strlen(json)},
        {"README.txt", readme, sizeof(readme) - 1},
    };
    httpd_resp_set_type(req, "application/zip");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=jetkvm-mini-diagnostics.zip");
    bool sent = diagnostics_zip_write(entries, sizeof(entries) / sizeof(entries[0]), send_chunk, req);
    cJSON_free(json);
    /* A failed transfer must remain incomplete, never become a valid empty ZIP. */
    return sent ? httpd_resp_send_chunk(req, NULL, 0) : ESP_FAIL;
}

esp_err_t diagnostics_handler(httpd_req_t *req)
{
    size_t path = strcspn(req->uri, "?");
    if (path == strlen("/diagnostics") && strncmp(req->uri, "/diagnostics", path) == 0) {
        return diagnostics_download(req);
    }
    if (path == strlen("/diagnostics/ethernet") && strncmp(req->uri, "/diagnostics/ethernet", path) == 0) {
        return ethernet_handler(req);
    }
    return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
}
