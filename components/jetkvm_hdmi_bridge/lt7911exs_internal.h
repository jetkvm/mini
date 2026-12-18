#ifndef LT7911EXS_INTERNAL_H
#define LT7911EXS_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "jetkvm_hdmi_bridge.h"

/* The tc_* entry points without a counterpart here have nothing to do for
 * this bridge: its firmware sequences its own receiver, PLL and CSI
 * transmitter. */
void lt7911exs_attach(jetkvm_hdmi_bridge_t *ctx);
void lt7911exs_hw_reset(jetkvm_hdmi_bridge_t *ctx);
esp_err_t lt7911exs_probe_chip(jetkvm_hdmi_bridge_t *ctx);
esp_err_t lt7911exs_set_csi(jetkvm_hdmi_bridge_t *ctx);
esp_err_t lt7911exs_enable_stream(jetkvm_hdmi_bridge_t *ctx, bool enable);
esp_err_t lt7911exs_set_hpd_output(jetkvm_hdmi_bridge_t *ctx, bool advertised);
esp_err_t lt7911exs_initial_setup(jetkvm_hdmi_bridge_t *ctx, uint32_t refclk_hz,
                                  const p4_edid_descriptor_t *edid);
esp_err_t lt7911exs_program_edid(jetkvm_hdmi_bridge_t *ctx,
                                 const p4_edid_descriptor_t *descriptor);
esp_err_t lt7911exs_get_sys_status(jetkvm_hdmi_bridge_t *ctx, uint8_t *sys_status);
esp_err_t lt7911exs_setup_lost(jetkvm_hdmi_bridge_t *ctx, bool *lost);
esp_err_t lt7911exs_get_detected_timings(jetkvm_hdmi_bridge_t *ctx,
                                         tc358743_timings_t *timings);
bool lt7911exs_wait_event(jetkvm_hdmi_bridge_t *ctx, uint32_t timeout_ms);
bool lt7911exs_take_events(jetkvm_hdmi_bridge_t *ctx);
void lt7911exs_log_signal_status(jetkvm_hdmi_bridge_t *ctx);

esp_err_t lt7911exs_raw_write(const uint8_t *data, size_t len);
esp_err_t lt7911exs_raw_read(uint8_t reg, uint8_t *data, size_t len);

/* Access to the registers of bank E0, the only ones the driver touches
 * while the bridge runs: opening the other banks to the host (E0:EE) stops
 * the bridge firmware for as long as they are open. */
esp_err_t lt7911exs_read(uint8_t bank, uint8_t reg, uint8_t *data, size_t len);
esp_err_t lt7911exs_write(uint8_t bank, uint8_t reg, uint8_t value);

/* Runs one command of the bridge firmware's host interface and waits for
 * its answer. ESP_ERR_NOT_SUPPORTED: the firmware in the bridge does not
 * have the interface or the command; ESP_ERR_TIMEOUT: no answer. */
esp_err_t lt7911exs_command(uint8_t command, uint8_t argument);
/* The same, with the result code of the firmware (LT_RESULT_xxx) when the
 * command was answered; ESP_OK then says only that there is an answer. */
esp_err_t lt7911exs_command_result(uint8_t command, uint8_t argument, uint8_t *result);
/* True when the bridge firmware has the host interface this driver uses. */
bool lt7911exs_has_interface(void);

/* Input variant (lt7911exs_<variant>.c, chosen by
 * CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_*). */

/* The receiver state (E0:AE) from which the bridge has: a source on the
 * input, its clock, the receiver PLL locked on it, a stable link; and the
 * state in which video is ready. The states are the input variant's. */
typedef struct {
    uint8_t source;
    uint8_t clock;
    uint8_t pll;
    uint8_t link;
    uint8_t ready;
} lt7911exs_rx_levels_t;
extern const lt7911exs_rx_levels_t lt7911exs_rx_levels;

/* Whether a source is connected to the input although the receiver state is
 * below lt7911exs_rx_levels.source. */
esp_err_t lt7911exs_input_source_present(bool *present);
/* false withdraws the input from the source, which then sees no display
 * (hot-plug low); true offers it again. */
esp_err_t lt7911exs_input_advertise(const char *log_tag, bool advertised);
/* True between lt7911exs_input_advertise(false) and (true). */
bool lt7911exs_input_withdrawn(void);
/* Makes a source that is attached but stuck before the receiver's
 * wait-for-plug state start over from the cable attach. */
esp_err_t lt7911exs_input_restart(void);
/* The bridge was reset. Its firmware starts with the input withdrawn and
 * waits for the driver to offer it. */
void lt7911exs_input_bridge_reset(void);
/* What the firmware reports about the input: withdrawn or offered. */
void lt7911exs_input_set_withdrawn(bool withdrawn);

/* Compares the bridge's firmware slot with the image built into this
 * firmware and programs the slot when they differ. *reset tells the caller
 * to reset the bridge: the slot was written, or the host access to the
 * other register banks, which stops the bridge firmware, could not be
 * closed. */
esp_err_t lt7911exs_firmware_sync(const char *log_tag, bool *reset);

#endif /* LT7911EXS_INTERNAL_H */
