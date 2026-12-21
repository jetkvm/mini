#include "sdkconfig.h"

#if CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_TYPEC

#include "lt7911exs_internal.h"
#include "lt7911exs_regs.h"

#include "esp_check.h"
#include "esp_log.h"

const lt7911exs_rx_levels_t lt7911exs_rx_levels = {
    .source = LT_DP_STATE_HPD,
    .clock = LT_DP_STATE_CDR,
    .pll = LT_DP_STATE_EQ,
    .link = LT_DP_STATE_LINK_OK,
    .ready = LT_DP_STATE_READY,
};

/* True while the firmware tells the source that there is no display. */
static bool s_hpd_withdrawn;
/* False until the firmware's state was read, or set by a command or a reset:
 * a failed read at the start must not pass for an offered input. */
static bool s_hpd_known;

/* The firmware reports a source when its CC detector sees the termination
 * and VBUS is present. */
esp_err_t lt7911exs_input_source_present(bool *present)
{
    uint8_t status = 0;
    *present = false;
    if (!lt7911exs_has_interface()) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_STATUS, &status, 1), "lt7911exs",
                        "status read failed");
    *present = (status & LT_STATUS_SOURCE_PRESENT) != 0;
    return ESP_OK;
}

/* There is no HPD pin to drive: the firmware reports hot-plug to the source
 * in a USB-PD Attention message. Withdrawn, the port stays attached and in
 * DP alt mode and the source sees no display; offered, it sees the display
 * appear and reads the EDID. */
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
    ESP_LOGI(log_tag, "DP hot-plug %s: %s", advertised ? "high" : "low", esp_err_to_name(ret));
    return ret;
}

bool lt7911exs_input_withdrawn(void)
{
    return s_hpd_withdrawn;
}

/* Rp on CC for three seconds and a new start of the port, done by the
 * firmware. */
esp_err_t lt7911exs_input_restart(void)
{
    return lt7911exs_command(LT_CMD_INPUT_RESTART, 0);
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
