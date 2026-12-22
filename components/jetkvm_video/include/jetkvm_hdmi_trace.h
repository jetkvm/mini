#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    HDMI_TRACE_NONE,
    HDMI_TRACE_CSI,
    HDMI_TRACE_PHY,
    HDMI_TRACE_ANALOG,
} hdmi_trace_action_t;

/* The ring keeps pointers to the event name and field list. Both must be
 * string literals. Never include request data, addresses or frame data. */
typedef struct {
    int64_t uptime_ms;
    const char *event;
    esp_err_t result;
    const char *fields;
    uint32_t values[8];
} hdmi_trace_event_t;

void hdmi_trace_record(hdmi_trace_event_t event);
void hdmi_trace_bridge_unavailable(bool unavailable);
esp_err_t hdmi_trace_request(hdmi_trace_action_t action);
bool hdmi_trace_pending(void);
hdmi_trace_action_t hdmi_trace_take(void);
void hdmi_trace_finish(hdmi_trace_action_t action, esp_err_t result);
typedef esp_err_t (*hdmi_trace_write_t)(void *ctx, const char *data, size_t size);
esp_err_t hdmi_trace_export(hdmi_trace_write_t write, void *ctx);
