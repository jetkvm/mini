#include "sdkconfig.h"

#if CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_HDMI

#include "lt7911exs_internal.h"
#include "lt7911exs_regs.h"

#include "esp_log.h"

const lt7911exs_rx_levels_t lt7911exs_rx_levels = {
    .source = LT_HDMI_STATE_WAIT_CLOCK,
    .clock = LT_HDMI_STATE_CLOCK_STABLE,
    .pll = LT_HDMI_STATE_EQ,
    .link = LT_HDMI_STATE_LINK_STABLE,
    .ready = LT_HDMI_STATE_READY,
};

/* The receiver leaves its wait-for-plug state as soon as it sees the
 * source's +5 V, so there is no source that the state does not show. */
esp_err_t lt7911exs_input_source_present(bool *present)
{
    *present = false;
    return ESP_OK;
}

/* True while the bridge firmware keeps HPD low for the driver. */
static bool s_hpd_withdrawn;
/* False until the firmware's state was read, or set by a command or a reset:
 * a failed read at the start must not pass for an offered input. */
static bool s_hpd_known;

/* The firmware lowers HPD and keeps its receiver stopped until the input is
 * offered again. */
esp_err_t lt7911exs_input_advertise(const char *log_tag, bool advertised)
{
    if (s_hpd_known && advertised == !s_hpd_withdrawn) {
        return ESP_OK;
    }
    esp_err_t ret = lt7911exs_command(LT_CMD_INPUT_OFFER, advertised ? 1 : 0);
    /* A command without an answer may have been taken. */
    s_hpd_known = ret == ESP_OK;
    if (ret == ESP_OK) {
        s_hpd_withdrawn = !advertised;
    }
    ESP_LOGI(log_tag, "HPD %s: %s", advertised ? "high" : "low", esp_err_to_name(ret));
    return ret;
}

bool lt7911exs_input_withdrawn(void)
{
    return s_hpd_withdrawn;
}

/* Not needed: lt7911exs_input_source_present() never reports a source that
 * the receiver state does not show. */
esp_err_t lt7911exs_input_restart(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

void lt7911exs_input_bridge_reset(void)
{
    s_hpd_withdrawn = true;
    s_hpd_known = true;
}

void lt7911exs_input_set_withdrawn(bool withdrawn)
{
    s_hpd_withdrawn = withdrawn;
    s_hpd_known = true;
}

#endif
