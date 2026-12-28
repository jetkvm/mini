#include "jetkvm_hdmi_trace.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TRACE_ROWS 1024
#define ACTION_WAIT_US 1500000

static EXT_RAM_BSS_ATTR hdmi_trace_event_t s_history[TRACE_ROWS];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint64_t s_count;
static struct {
    hdmi_trace_action_t action;
    bool running;
    bool bridge_unavailable;
    int64_t deadline_us;
    esp_err_t result;
} s_request;

static const char *const s_expired[] = {
    [HDMI_TRACE_CSI] = "manualCsiExpired",
    [HDMI_TRACE_PHY] = "manualPhyExpired",
    [HDMI_TRACE_ANALOG] = "manualAnalogExpired",
};
static const char *const s_result[] = {
    [HDMI_TRACE_CSI] = "manualCsiResult",
    [HDMI_TRACE_PHY] = "manualPhyResult",
    [HDMI_TRACE_ANALOG] = "manualAnalogResult",
};

void hdmi_trace_bridge_unavailable(bool unavailable)
{
    portENTER_CRITICAL(&s_lock);
    s_request.bridge_unavailable = unavailable;
    if (unavailable && !s_request.running && s_request.action != HDMI_TRACE_NONE) {
        s_request.result = ESP_ERR_NOT_SUPPORTED;
        s_request.action = HDMI_TRACE_NONE;
    }
    portEXIT_CRITICAL(&s_lock);
}

void hdmi_trace_record(hdmi_trace_event_t event)
{
    portENTER_CRITICAL(&s_lock);
    event.uptime_ms = esp_timer_get_time() / 1000;
    s_history[s_count++ % TRACE_ROWS] = event;
    portEXIT_CRITICAL(&s_lock);
}

/* The HTTP task owns a single request. Cancel only unclaimed actions, so a
 * timed-out request cannot reset a different source seconds later. */
esp_err_t hdmi_trace_request(hdmi_trace_action_t action)
{
    const int64_t deadline_us = esp_timer_get_time() + ACTION_WAIT_US;
    portENTER_CRITICAL(&s_lock);
    if (s_request.bridge_unavailable) {
        portEXIT_CRITICAL(&s_lock);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (s_request.action != HDMI_TRACE_NONE) {
        portEXIT_CRITICAL(&s_lock);
        return ESP_ERR_NOT_FINISHED;
    }
    s_request.action = action;
    s_request.deadline_us = deadline_us;
    portEXIT_CRITICAL(&s_lock);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(20));
        portENTER_CRITICAL(&s_lock);
        if (s_request.action == HDMI_TRACE_NONE) {
            const esp_err_t result = s_request.result;
            portEXIT_CRITICAL(&s_lock);
            return result;
        }
        if (esp_timer_get_time() >= deadline_us) {
            const bool running = s_request.running;
            if (!running) s_request.action = HDMI_TRACE_NONE;
            portEXIT_CRITICAL(&s_lock);
            if (!running) {
                hdmi_trace_record((hdmi_trace_event_t){
                    .event = s_expired[action],
                    .result = ESP_ERR_TIMEOUT,
                });
            }
            return running ? ESP_ERR_NOT_FINISHED : ESP_ERR_TIMEOUT;
        }
        portEXIT_CRITICAL(&s_lock);
    }
}

bool hdmi_trace_pending(void)
{
    portENTER_CRITICAL(&s_lock);
    bool pending = s_request.action != HDMI_TRACE_NONE && !s_request.running;
    portEXIT_CRITICAL(&s_lock);
    return pending;
}

hdmi_trace_action_t hdmi_trace_take(void)
{
    hdmi_trace_action_t action = HDMI_TRACE_NONE;
    portENTER_CRITICAL(&s_lock);
    if (s_request.action && !s_request.running &&
        esp_timer_get_time() < s_request.deadline_us) {
        action = s_request.action;
        s_request.running = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return action;
}

void hdmi_trace_finish(hdmi_trace_action_t action, esp_err_t result)
{
    hdmi_trace_record((hdmi_trace_event_t){
        .event = s_result[action],
        .result = result,
    });
    portENTER_CRITICAL(&s_lock);
    s_request.result = result == ESP_ERR_TIMEOUT ? ESP_FAIL : result;
    s_request.running = false;
    s_request.action = HDMI_TRACE_NONE;
    portEXIT_CRITICAL(&s_lock);
}

static int render_event(char *line, size_t size, const hdmi_trace_event_t *event,
                        bool first)
{
    int used = snprintf(line, size,
                        "%s{\"ms\":%" PRId64 ",\"event\":\"%s\",\"result\":%d",
                        first ? "" : ",\n", event->uptime_ms, event->event,
                        event->result);
    const char *field = event->fields;
    for (size_t i = 0; field && *field; ++i) {
        if (i >= sizeof(event->values) / sizeof(event->values[0]) ||
            used < 0 || (size_t)used >= size) return -1;
        size_t length = strcspn(field, ",");
        int written = snprintf(line + used, size - used, ",\"%.*s\":%" PRIu32,
                               (int)length, field, event->values[i]);
        if (written < 0) return -1;
        used += written;
        field += length;
        if (*field) ++field;
    }
    if (used < 0 || (size_t)used >= size) return -1;
    line[used++] = '}';
    return used;
}

esp_err_t hdmi_trace_export(hdmi_trace_write_t write, void *ctx)
{
    char line[384];
    portENTER_CRITICAL(&s_lock);
    const uint64_t end = s_count;
    portEXIT_CRITICAL(&s_lock);
    uint64_t begin = end > TRACE_ROWS ? end - TRACE_ROWS : 0;
    int length = snprintf(line, sizeof(line),
                          "{\"version\":1,\"dropped\":%" PRIu64 ",\"events\":[\n",
                          begin);
    esp_err_t result = write(ctx, line, length);
    uint32_t skipped = 0;
    bool first = true;
    for (uint64_t i = begin; result == ESP_OK && i < end; i++) {
        /* Do not hold the capture task up while sending to a slow client. */
        portENTER_CRITICAL(&s_lock);
        if (s_count - i > TRACE_ROWS) {
            portEXIT_CRITICAL(&s_lock);
            ++skipped;
            continue;
        }
        hdmi_trace_event_t event = s_history[i % TRACE_ROWS];
        portEXIT_CRITICAL(&s_lock);
        length = render_event(line, sizeof(line), &event, first);
        if (length <= 0) return ESP_ERR_INVALID_SIZE;
        result = write(ctx, line, length);
        first = false;
    }
    if (result != ESP_OK) return result;
    length = snprintf(line, sizeof(line), "\n],\"overwrittenDuringDownload\":%" PRIu32 "}\n",
                      skipped);
    return write(ctx, line, length);
}
