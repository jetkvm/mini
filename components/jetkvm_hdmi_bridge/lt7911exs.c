/* LT7911EXS -> MIPI-CSI bridge driver.
 *
 * The part of the bridge API of include/jetkvm_hdmi_bridge.h that has work
 * to do on boards that carry an LT7911EXS in place of the TC358743;
 * jetkvm_hdmi_bridge.c calls it when it found the bridge at the LT7911EXS's
 * I2C address. See README.md for the wiring and the register map. The
 * bridge runs its own firmware, which owns the receiver and the timing of
 * the CSI transmitter. The driver reads its status and, through the
 * firmware's host interface, supplies the EDID, the lane count and clock
 * mode, starts and stops the CSI output, and withdraws the input from the
 * source. What depends on the input (USB-C or HDMI) is in
 * lt7911exs_<variant>.c. */

#include "sdkconfig.h"

#include "jetkvm_hdmi_bridge.h"
#include "lt7911exs_internal.h"
#include "lt7911exs_regs.h"
#include "tc358743_regs.h"

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"

static i2c_master_dev_handle_t s_dev;
/* Automatic re-attach, see lt7911exs_get_sys_status(). */
static int64_t s_wait_since_us;
/* Not 0: the driver itself detached, and attaches again at this time. */
static unsigned s_restart_count;


static esp_err_t lt_write(uint8_t reg, uint8_t value)
{
    const uint8_t buffer[2] = { reg, value };
    return i2c_master_transmit(s_dev, buffer, sizeof(buffer), 100);
}

esp_err_t lt7911exs_raw_write(const uint8_t *data, size_t len)
{
    return i2c_master_transmit(s_dev, data, len, 200);
}

esp_err_t lt7911exs_raw_read(uint8_t reg, uint8_t *data, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, data, len, 200);
}

esp_err_t lt7911exs_read(uint8_t bank, uint8_t reg, uint8_t *data, size_t len)
{
    esp_err_t err = lt_write(LT_REG_BANK, bank);
    if (err == ESP_OK) {
        err = i2c_master_transmit_receive(s_dev, &reg, 1, data, len, 100);
    }
    return err;
}

esp_err_t lt7911exs_write(uint8_t bank, uint8_t reg, uint8_t value)
{
    esp_err_t err = lt_write(LT_REG_BANK, bank);
    if (err == ESP_OK) {
        err = lt_write(reg, value);
    }
    return err;
}

/* Writes len (at most 16) bytes from reg on, in one transfer. */
static esp_err_t lt_write_block(uint8_t reg, const uint8_t *data, size_t len)
{
    uint8_t buffer[1 + 16];
    ESP_RETURN_ON_FALSE(len <= 16, ESP_ERR_INVALID_SIZE, "lt7911exs", "block too long");
    buffer[0] = reg;
    memcpy(&buffer[1], data, len);
    /* lt7911exs_write() selects the bank; it writes the first byte, which
     * the block write then repeats. */
    ESP_RETURN_ON_ERROR(lt7911exs_write(LT_BANK_STATUS, reg, data[0]), "lt7911exs", "block start");
    return lt7911exs_raw_write(buffer, 1 + len);
}

/* How often the cause register is read while no interrupt says that causes
 * are pending. */
#define LT_INT_POLL_US 200000

#if CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INT

/* Falling edges of the bridge's interrupt line: one for each status event
 * the firmware has published. */
static uint32_t s_int_edges;

/* Given at every edge; lt_int_wait() takes it. */
static SemaphoreHandle_t s_int_event;

/* The handler switches the interrupt off, and lt_int_arm() switches it on
 * again once the driver has dealt with the edge. The firmware holds the
 * line low until then, so nothing is missed, and a line that toggles
 * without that protocol (a board that wires it to something else) cannot
 * keep the CPU in the handler. */
static void IRAM_ATTR lt_int_isr(void *arg)
{
    (void)arg;
    BaseType_t woken = pdFALSE;
    gpio_intr_disable(TC358743_INT);
    __atomic_fetch_add(&s_int_edges, 1U, __ATOMIC_RELAXED);
    xSemaphoreGiveFromISR(s_int_event, &woken);
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void lt_int_setup(void)
{
    const gpio_config_t int_cfg = {
        .pin_bit_mask = 1ULL << TC358743_INT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&int_cfg));
    if (s_int_event == NULL) {
        s_int_event = xSemaphoreCreateBinary();
        ESP_ERROR_CHECK(s_int_event != NULL ? ESP_OK : ESP_ERR_NO_MEM);
    }
    /* The ISR service may already be installed by another component. */
    const esp_err_t service = gpio_install_isr_service(0);
    ESP_ERROR_CHECK(service == ESP_ERR_INVALID_STATE ? ESP_OK : service);
    ESP_ERROR_CHECK(gpio_isr_handler_add(TC358743_INT, lt_int_isr, NULL));
}

static void lt_int_arm(void)
{
    (void)gpio_intr_enable(TC358743_INT);
}

/* True while the firmware holds the line low: causes are pending. */
static bool lt_int_pending(void)
{
    return gpio_get_level(TC358743_INT) == 0;
}

static bool lt_int_wait(uint32_t timeout_ms)
{
    return xSemaphoreTake(s_int_event, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static int lt_int_level(void)
{
    return gpio_get_level(TC358743_INT);
}

static uint32_t lt_int_edges(void)
{
    return __atomic_load_n(&s_int_edges, __ATOMIC_RELAXED);
}

#else

/* Without the interrupt line the driver learns of events from the cause
 * register, read at LT_INT_POLL_US intervals. */
static void lt_int_setup(void)
{
}

static void lt_int_arm(void)
{
}

static bool lt_int_pending(void)
{
    return false;
}

static bool lt_int_wait(uint32_t timeout_ms)
{
    vTaskDelay(pdMS_TO_TICKS(timeout_ms));
    return false;
}

static int lt_int_level(void)
{
    return -1;
}

static uint32_t lt_int_edges(void)
{
    return 0;
}

#endif

/* Interface version of the firmware in the bridge, 0 without the interface. */
static uint8_t s_interface;
static uint8_t s_command_seq;
/* The firmware starts a command when the sequence number is written. */
static bool s_command_started;

bool lt7911exs_has_interface(void)
{
    return s_interface == LT_IF_VERSION;
}

/* Reads the identification of the firmware's host interface. Called after
 * every start of the bridge firmware. */
static void lt_read_interface(const char *log_tag)
{
    uint8_t id = 0;
    s_interface = 0;
    if (lt7911exs_read(LT_BANK_STATUS, LT_E0_IF_ID, &id, 1) != ESP_OK ||
        (id & LT_IF_ID_MASK) != LT_IF_ID) {
        ESP_LOGW(log_tag, "bridge firmware has no host interface");
        return;
    }
    s_interface = id & (uint8_t)~LT_IF_ID_MASK;
    if (s_interface != LT_IF_VERSION) {
        ESP_LOGW(log_tag, "bridge host interface version %u, this driver uses %u", s_interface,
                 LT_IF_VERSION);
    } else {
        /* The firmware starts with its input withdrawn; it may also have
         * been running, with the input offered, across a restart of the
         * Mini. */
        uint8_t status = 0;
        if (lt7911exs_read(LT_BANK_STATUS, LT_E0_STATUS, &status, 1) == ESP_OK) {
            lt7911exs_input_set_withdrawn((status & LT_STATUS_INPUT_WITHDRAWN) != 0);
        }
        ESP_LOGI(log_tag, "bridge host interface version %u, input %s", s_interface,
                 (status & LT_STATUS_INPUT_WITHDRAWN) ? "withdrawn" : "offered");
    }
}

esp_err_t lt7911exs_command_result(uint8_t command, uint8_t argument, uint8_t *result)
{
    *result = 0xff;
    s_command_started = false;
    if (!lt7911exs_has_interface()) {
        /* The firmware may not have been up yet at the last look. */
        lt_read_interface("lt7911exs");
    }
    if (!lt7911exs_has_interface()) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint8_t seq = 0;
    /* The firmware starts from the sequence number it finds, so follow it. */
    ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_CMD_SEQ, &seq, 1), "lt7911exs",
                        "command sequence read");
    if (s_command_seq == seq || s_command_seq == 0) {
        s_command_seq = (uint8_t)(seq + 1U);
    }
    if (s_command_seq == 0 || s_command_seq == seq) {
        s_command_seq = (uint8_t)(seq + 2U);
    }
    seq = s_command_seq++;
    ESP_RETURN_ON_ERROR(lt7911exs_write(LT_BANK_STATUS, LT_E0_CMD, command), "lt7911exs", "command");
    ESP_RETURN_ON_ERROR(lt7911exs_write(LT_BANK_STATUS, LT_E0_CMD_ARG, argument), "lt7911exs",
                        "command argument");
    ESP_RETURN_ON_ERROR(lt_write(LT_REG_BANK, LT_BANK_STATUS), "lt7911exs", "command bank");
    s_command_started = true;
    ESP_RETURN_ON_ERROR(lt_write(LT_E0_CMD_SEQ, seq), "lt7911exs", "command sequence");
    /* The firmware takes commands in its main loop, which can be busy for
     * some hundred milliseconds in a link training. */
    for (int tries = 0; tries < 100; ++tries) {
        uint8_t done = 0;
        ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_ACK_SEQ, &done, 1), "lt7911exs",
                            "command answer read");
        if (done == seq) {
            /* The result was written before the sequence number. */
            uint8_t status = 0;
            ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_STATUS, &status, 1),
                                "lt7911exs", "command result read");
            *result = status & LT_STATUS_RESULT_MASK;
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t lt7911exs_command(uint8_t command, uint8_t argument)
{
    uint8_t result = 0;
    esp_err_t error = lt7911exs_command_result(command, argument, &result);
    if (error == ESP_OK && result != LT_RESULT_OK) {
        error = ESP_ERR_NOT_SUPPORTED;
    }
    return error;
}

void lt7911exs_attach(jetkvm_hdmi_bridge_t *ctx)
{
    if (s_dev != NULL) {
        return;
    }
    const i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = LT7911EXS_I2C_ADDR,
        .scl_speed_hz = TC358743_I2C_SPEED_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(ctx->i2c_bus, &dev_config, &s_dev));
    lt_int_setup();
}

static bool s_pulse_owed;

static void lt_pulse_reset(jetkvm_hdmi_bridge_t *ctx)
{
    ESP_LOGW(ctx->log_tag, "pulsing bridge RESETN");
    ESP_ERROR_CHECK(gpio_set_level(TC358743_RST, 0));
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_ERROR_CHECK(gpio_set_level(TC358743_RST, 1));
    /* The bridge loads its firmware from flash before it answers. */
    vTaskDelay(pdMS_TO_TICKS(LT_BOOT_MS));
    lt7911exs_input_bridge_reset();
    s_pulse_owed = false;
}

/* A reset drops the source's link, so the bridge gets one only when it does
 * not answer. */
void lt7911exs_hw_reset(jetkvm_hdmi_bridge_t *ctx)
{
    if (i2c_master_probe(ctx->i2c_bus, LT7911EXS_I2C_ADDR, 100) == ESP_OK) {
        ESP_LOGI(ctx->log_tag, "bridge answers; RESETN left high");
        return;
    }
    lt_pulse_reset(ctx);
}

esp_err_t lt7911exs_probe_chip(jetkvm_hdmi_bridge_t *ctx)
{
    esp_err_t probe = i2c_master_probe(ctx->i2c_bus, LT7911EXS_I2C_ADDR, 100);
    if (probe != ESP_OK) {
        ESP_LOGW(ctx->log_tag, "bridge address 0x%02x did not acknowledge: %s",
                 LT7911EXS_I2C_ADDR, esp_err_to_name(probe));
        lt_pulse_reset(ctx);
        probe = i2c_master_probe(ctx->i2c_bus, LT7911EXS_I2C_ADDR, 100);
        ESP_RETURN_ON_ERROR(probe, ctx->log_tag, "bridge silent after reset");
    }

    uint8_t state[2] = { 0 };
    ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_RX_STATE, state,
                                sizeof(state)),
                        ctx->log_tag, "state read failed");
    ESP_LOGI(ctx->log_tag, "LT7911EXS rx_state=%u tx_state=%u", state[0], state[1]);
#if CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_EMBED_FIRMWARE
    /* Once per start of the Mini: a later probe (bridge reset from the
     * video task) finds the slot as this one left it. */
    static bool s_firmware_checked;
    if (!s_firmware_checked) {
        s_firmware_checked = true;
        bool reset = false;
        const esp_err_t sync = lt7911exs_firmware_sync(ctx->log_tag, &reset);
        if (reset) {
            /* Start the new image (or, after a failure, whatever boots). */
            lt_pulse_reset(ctx);
            ESP_RETURN_ON_ERROR(sync, ctx->log_tag, "bridge firmware update failed");
        }
        if (sync != ESP_OK) {
            ESP_LOGE(ctx->log_tag, "bridge firmware check failed: %s; continuing with the "
                     "firmware in the bridge", esp_err_to_name(sync));
        }
    }
#endif
    lt_read_interface(ctx->log_tag);
    return ESP_OK;
}

/* What LT_E0_TX_CONFIG holds; zero is the firmware's state after a reset. */
static uint8_t s_tx_config;

/* Lane count and clock mode of the candidate go to the firmware, which
 * configures its transmitter again when they changed. The D-PHY timing of
 * the preset is the firmware's own. */
esp_err_t lt7911exs_set_csi(jetkvm_hdmi_bridge_t *ctx)
{
    const tc358743_capture_candidate_t *candidate = ctx->active_candidate;
    uint8_t config = 0;
    if (candidate != NULL) {
        /* Two lanes are the firmware's default and are written as 0. */
        config = candidate->data_lane_num == 2 ? 0 : candidate->data_lane_num;
        if (candidate->continuous_clock) {
            config |= LT_TX_CONFIG_CONTINUOUS_CLOCK;
        }
    }
    if (config == s_tx_config) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(lt7911exs_write(LT_BANK_STATUS, LT_E0_TX_CONFIG, config), ctx->log_tag,
                        "transmitter configuration write failed");
    ESP_RETURN_ON_ERROR(lt7911exs_command(LT_CMD_TX_CONFIGURE, 0), ctx->log_tag,
                        "transmitter configuration not taken");
    s_tx_config = config;
    ESP_LOGI(ctx->log_tag, "bridge transmitter: %u lanes, %s clock",
             (config & 0x07) ? (unsigned)(config & 0x07) : 2U,
             (config & LT_TX_CONFIG_CONTINUOUS_CLOCK) ? "continuous" : "non-continuous");
    /* The transmitter locks its PLL and comes back to the waiting state. */
    for (int tries = 0; tries < 100; ++tries) {
        uint8_t state = 0;
        ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_TX_STATE, &state, 1),
                            ctx->log_tag, "transmitter state read failed");
        if (state == LT_TX_STATE_WAIT_OUTPUT || state < LT_TX_STATE_PLL) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_ERR_TIMEOUT;
}

/* From the transmitter state "running" to frames on the lanes: up to two
 * frame times at 30 Hz. */
#define LT_OUTPUT_START_MS 70

/* The bridge keeps its CSI output off until the host enables it, so that the
 * P4 receiver, which has to see the clock lane in the stop state when it
 * starts, is up first. The transmitter is configured while it waits
 * (LT_TX_STATE_WAIT_OUTPUT) and runs within a few passes of the firmware's
 * main loop after the enable. */
static esp_err_t lt_output_enable(jetkvm_hdmi_bridge_t *ctx, bool enable, bool *unchanged)
{
    *unchanged = false;
    const uint8_t want = enable ? LT_TX_STATE_RUN : LT_TX_STATE_WAIT_OUTPUT;
    ESP_RETURN_ON_ERROR(lt7911exs_write(LT_BANK_STATUS, LT_E0_OUTPUT_ENABLE, enable ? 1 : 0),
                        ctx->log_tag, "output enable write failed");
    for (int tries = 0; tries < 50; ++tries) {
        uint8_t state = 0;
        ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_TX_STATE, &state, 1),
                            ctx->log_tag, "transmitter state read failed");
        /* Below the waiting state there is no video to start or stop. */
        if (state < LT_TX_STATE_WAIT_OUTPUT) {
            return ESP_OK;
        }
        if (state == want) {
            if (enable) {
                /* The transmitter starts with its lane initialisation and
                 * then waits for the next frame of the source. The caller
                 * expects frames from here on. */
                vTaskDelay(pdMS_TO_TICKS(LT_OUTPUT_START_MS));
            }
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(ctx->log_tag, "bridge output did not %s", enable ? "start" : "stop");
    *unchanged = true;
    return ESP_ERR_TIMEOUT;
}

esp_err_t lt7911exs_enable_stream(jetkvm_hdmi_bridge_t *ctx, bool enable)
{
    bool unchanged = false;
    const esp_err_t error = lt_output_enable(ctx, enable, &unchanged);
    /* A bridge that answers and keeps its output on is a fault: the P4
     * receiver has to see the clock lane in the stop state at its next start. */
    if (enable || error == ESP_OK || unchanged) {
        return error;
    }
    /* The callers stop the stream on their way out of a failure and treat
     * an error here as fatal. A bridge that does not answer (it is being
     * reset) sends nothing, and after a reset its output is off anyway. */
    ESP_LOGW(ctx->log_tag, "bridge output stop not confirmed: %s", esp_err_to_name(error));
    return ESP_OK;
}


/* A source can keep stale state for a bridge that restarted under it (the
 * Mini was powered off and on with the cable in place): the source is
 * there, but it never starts sending again and the receiver waits for a
 * plug forever. A restart of the input (lt7911exs_input_restart) makes it
 * start over, as replugging does. Tried after LT_RESTART_FIRST_US in that
 * state, then every LT_RESTART_RETRY_US, LT_RESTART_MAX times per wait. */
#define LT_RESTART_FIRST_US 6000000
#define LT_RESTART_RETRY_US 30000000
#define LT_RESTART_MAX      3

/* The EDID the firmware presents in place of its built-in one, kept so that
 * it can be loaded again after the bridge firmware restarted. */
static uint8_t s_edid[256];
static size_t s_edid_size;
static bool s_restore_pending;
static bool s_offer_wanted;

static esp_err_t lt_edid_present(jetkvm_hdmi_bridge_t *ctx, const char *label);

esp_err_t lt7911exs_set_hpd_output(jetkvm_hdmi_bridge_t *ctx, bool advertised)
{
    s_offer_wanted = advertised;
    if (advertised) {
        /* A firmware that restarted while nobody read its events is back
         * on its built-in EDID. */
        (void)lt7911exs_take_events(ctx);
        if (s_restore_pending) {
            return lt_edid_present(ctx, "(again, bridge restarted)");
        }
    }
    const esp_err_t error = lt7911exs_input_advertise(ctx->log_tag, advertised);
    if (!advertised && error == ESP_OK) {
        s_pulse_owed = false;
    }
    return error;
}

esp_err_t lt7911exs_initial_setup(jetkvm_hdmi_bridge_t *ctx, uint32_t refclk_hz,
                                  const p4_edid_descriptor_t *edid)
{
    ctx->refclk_hz = refclk_hz;
    const esp_err_t error = lt7911exs_program_edid(ctx, edid);
    if (error != ESP_OK) {
        /* The source still gets a display, with the EDID built into the
         * bridge firmware, until the caller's next setup. */
        ESP_LOGW(ctx->log_tag, "EDID not programmed: %s", esp_err_to_name(error));
    }
    const esp_err_t offered = lt7911exs_set_hpd_output(ctx, true);
    return error != ESP_OK ? error : offered;
}

/* Loads s_edid into the firmware: 16 bytes at a time through the data
 * window into its staging copy, then the command that checks the block
 * checksums and puts the EDID in use. *changed is false when the firmware
 * was using that EDID already. */
static esp_err_t lt_edid_load(const char *log_tag, bool *changed)
{
    *changed = false;
    for (size_t offset = 0; offset < s_edid_size; offset += LT_EDID_CHUNK) {
        uint8_t verify[LT_EDID_CHUNK];
        ESP_RETURN_ON_ERROR(lt_write_block(LT_E0_EDID_WINDOW, &s_edid[offset], LT_EDID_CHUNK),
                            log_tag, "edid window write failed at %u", (unsigned)offset);
        ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_EDID_WINDOW, verify,
                                           sizeof(verify)),
                            log_tag, "edid window readback failed at %u", (unsigned)offset);
        ESP_RETURN_ON_FALSE(memcmp(verify, &s_edid[offset], sizeof(verify)) == 0,
                            ESP_ERR_INVALID_RESPONSE, log_tag, "edid window mismatch at %u",
                            (unsigned)offset);
        ESP_RETURN_ON_ERROR(lt7911exs_command(LT_CMD_EDID_WRITE,
                                              (uint8_t)(offset / LT_EDID_CHUNK)),
                            log_tag, "edid chunk %u not taken", (unsigned)(offset / LT_EDID_CHUNK));
    }
    uint8_t result = 0;
    const esp_err_t used = lt7911exs_command_result(LT_CMD_EDID_USE,
                                                    (uint8_t)(s_edid_size / 128U), &result);
    /* A command whose answer is lost may have been done. */
    *changed = used == ESP_OK ? result == LT_RESULT_OK : s_command_started;
    ESP_RETURN_ON_ERROR(used, log_tag, "no answer to the EDID");
    ESP_RETURN_ON_FALSE(result == LT_RESULT_OK || result == LT_RESULT_UNCHANGED,
                        ESP_ERR_INVALID_RESPONSE, log_tag,
                        "the bridge firmware rejected the EDID (%u)", result);
    return ESP_OK;
}

/* The firmware takes the EDID while it runs. When that changed the EDID it
 * presents, the input is withdrawn from the source for a while and offered
 * again, so that the source reads it, as HPD does it for the TC358743. An
 * EDID the firmware was using already (the Mini restarted, the bridge did
 * not) leaves a source alone that has the input. The firmware starts with
 * its input withdrawn, so after a start of the bridge the source sees it
 * for the first time once the EDID is in place. A caller that withdrew the
 * input (lt7911exs_set_hpd_output) keeps it withdrawn. A source that has
 * the input and did not see it withdrawn after a new EDID is owed that. */
static esp_err_t lt_edid_present(jetkvm_hdmi_bridge_t *ctx, const char *label)
{
    bool changed = false;
    const esp_err_t loaded = lt_edid_load(ctx->log_tag, &changed);
    if (changed && !lt7911exs_input_withdrawn()) {
        s_pulse_owed = true;
    }
    ESP_RETURN_ON_ERROR(loaded, ctx->log_tag, "EDID not loaded");
    ESP_LOGI(ctx->log_tag, "%u-byte EDID %s: %s", (unsigned)s_edid_size, label,
             changed ? "loaded" : "in use already");
    esp_err_t error = ESP_OK;
    if (s_offer_wanted && (s_pulse_owed || lt7911exs_input_withdrawn())) {
        if (!lt7911exs_input_withdrawn()) {
            error = lt7911exs_input_advertise(ctx->log_tag, false);
            if (error == ESP_OK) {
                s_pulse_owed = false;
                /* Long enough for the source to take the input as gone. */
                vTaskDelay(pdMS_TO_TICKS(TC_HPD_LOW_MIN_MS));
            }
        }
        const esp_err_t offered = lt7911exs_input_advertise(ctx->log_tag, true);
        /* The source starts over from here; so does the wait of the
         * automatic restart in lt7911exs_get_sys_status(). */
        s_wait_since_us = 0;
        if (error == ESP_OK) {
            error = offered;
        }
    }
    if (error == ESP_OK) {
        s_restore_pending = false;
    }
    return error;
}

esp_err_t lt7911exs_program_edid(jetkvm_hdmi_bridge_t *ctx,
                                 const p4_edid_descriptor_t *descriptor)
{
    ESP_RETURN_ON_FALSE(descriptor && descriptor->bytes &&
                            (descriptor->size == 128U || descriptor->size == 256U),
                        ESP_ERR_INVALID_ARG, ctx->log_tag, "invalid EDID descriptor");
    for (size_t block = 0; block < descriptor->size / 128U; block++) {
        uint8_t checksum = 0;
        for (size_t i = 0; i < 128; i++) {
            checksum += descriptor->bytes[block * 128U + i];
        }
        ESP_RETURN_ON_FALSE(checksum == 0, ESP_ERR_INVALID_CRC, ctx->log_tag,
                            "EDID block %u checksum invalid", (unsigned)block);
    }
    memcpy(s_edid, descriptor->bytes, descriptor->size);
    s_edid_size = descriptor->size;
    s_offer_wanted = true;
    return lt_edid_present(ctx, descriptor->label);
}

/* Maps the bridge's receiver state onto the TC358743 SYS_STATUS bits that
 * jetkvm_video reads: DDC5V = source attached, TMDS/PHY_PLL/PHY_SCDT = link
 * training progress, SYNC = video ready and the CSI transmitter configured. */
esp_err_t lt7911exs_get_sys_status(jetkvm_hdmi_bridge_t *ctx, uint8_t *sys_status)
{
    uint8_t state[2] = { 0 };
    ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_RX_STATE, state,
                                sizeof(state)),
                        ctx->log_tag, "state read failed");
    uint8_t status = 0;
    const int64_t now_us = esp_timer_get_time();
    if (lt7911exs_input_withdrawn()) {
        /* Ours to restore; report the cable so the caller raises HPD. */
        status |= MASK_S_DDC5V;
    } else if (state[0] >= lt7911exs_rx_levels.source) {
        status |= MASK_S_DDC5V;
        s_wait_since_us = 0;
        s_restart_count = 0;
    } else {
        bool attached = false;
        ESP_RETURN_ON_ERROR(lt7911exs_input_source_present(&attached), ctx->log_tag,
                            "attach read failed");
        if (!attached) {
            s_wait_since_us = 0;
            s_restart_count = 0;
        } else {
            status |= MASK_S_DDC5V;
            if (s_wait_since_us == 0) {
                s_wait_since_us = now_us;
            } else if (s_restart_count < LT_RESTART_MAX &&
                       now_us - s_wait_since_us >=
                           (s_restart_count == 0 ? LT_RESTART_FIRST_US : LT_RESTART_RETRY_US)) {
                ESP_LOGW(ctx->log_tag, "source present but the receiver waits for a plug (rx_state=%u); "
                         "restarting the input, try %u of %u",
                         state[0], s_restart_count + 1U, (unsigned)LT_RESTART_MAX);
                if (lt7911exs_input_restart() == ESP_OK) {
                    s_wait_since_us = now_us;
                    s_restart_count++;
                }
            }
        }
    }
    if (state[0] >= lt7911exs_rx_levels.clock) {
        status |= MASK_S_TMDS;
    }
    if (state[0] >= lt7911exs_rx_levels.pll) {
        status |= MASK_S_PHY_PLL;
    }
    if (state[0] >= lt7911exs_rx_levels.link) {
        status |= MASK_S_PHY_SCDT;
    }
    if (state[0] == lt7911exs_rx_levels.ready && state[1] >= LT_TX_STATE_WAIT_OUTPUT) {
        status |= MASK_S_SYNC;
    }
    *sys_status = status;
    return ESP_OK;
}

/* A firmware that started again reports it as an interrupt cause, and
 * lt7911exs_take_events() then loads the EDID and offers the input anew,
 * again on its later calls until that worked, so the setup is never lost
 * while the bridge answers. */
esp_err_t lt7911exs_setup_lost(jetkvm_hdmi_bridge_t *ctx, bool *lost)
{
    uint8_t block[2] = { 0 };
    ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_IF_ID, block, sizeof(block)),
                        ctx->log_tag, "interface id read failed");
    /* The caller does not read the events in each of its states. */
    if ((block[1] & LT_INT_RESTART) != 0 || s_restore_pending) {
        (void)lt7911exs_take_events(ctx);
    }
    *lost = false;
    return ESP_OK;
}

esp_err_t lt7911exs_get_detected_timings(jetkvm_hdmi_bridge_t *ctx,
                                         tc358743_timings_t *timings)
{
    uint8_t state[2] = { 0 };
    uint8_t info[LT_E0_INFO_LEN] = { 0 };

    memset(timings, 0, sizeof(*timings));
    ESP_RETURN_ON_FALSE(!lt7911exs_input_withdrawn(), ESP_ERR_NOT_FOUND, ctx->log_tag,
                        "the input is withdrawn from the source");
    ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_RX_STATE, state,
                                sizeof(state)),
                        ctx->log_tag, "state read failed");
    ESP_RETURN_ON_FALSE(state[0] == lt7911exs_rx_levels.ready &&
                        state[1] >= LT_TX_STATE_WAIT_OUTPUT,
                        ESP_ERR_NOT_FOUND, ctx->log_tag,
                        "no signal rx_state=%u tx_state=%u", state[0], state[1]);

    /* The firmware writes the block byte by byte. Two reads that agree are
     * not in the middle of an update. */
    uint8_t again[LT_E0_INFO_LEN] = { 0 };
    for (int tries = 0;; ++tries) {
        ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_INFO, info, sizeof(info)),
                            ctx->log_tag, "timing read failed");
        ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_INFO, again, sizeof(again)),
                            ctx->log_tag, "timing read failed");
        if (memcmp(info, again, sizeof(info)) == 0) {
            break;
        }
        ESP_RETURN_ON_FALSE(tries < 3, ESP_ERR_INVALID_RESPONSE, ctx->log_tag,
                            "timing block keeps changing");
    }
    const uint32_t pixel_khz = ((uint32_t)info[1] << 16) | ((uint32_t)info[2] << 8) | info[3];
    timings->frame_width = (uint16_t)((info[4] << 8) | info[5]);
    timings->frame_height = (uint16_t)((info[6] << 8) | info[7]);
    timings->width = (uint16_t)((info[8] << 8) | info[9]);
    timings->height = (uint16_t)((info[10] << 8) | info[11]);

    const uint32_t frame_pixels = (uint32_t)timings->frame_width * timings->frame_height;
    if (timings->width < 640 || timings->height < 480 ||
        timings->width > 1920 || timings->height > 1080 ||
        timings->frame_width < timings->width ||
        timings->frame_height < timings->height || pixel_khz == 0) {
        ESP_LOGW(ctx->log_tag, "unstable timing de=%ux%u frame=%ux%u pclk=%" PRIu32 "kHz",
                 timings->width, timings->height, timings->frame_width,
                 timings->frame_height, pixel_khz);
        return ESP_ERR_INVALID_RESPONSE;
    }
    timings->fps = (uint16_t)((pixel_khz * 1000ULL + frame_pixels / 2) / frame_pixels);
    timings->frame_interval_x10ms =
        (uint16_t)(((uint64_t)frame_pixels * 10 + pixel_khz / 2) / pixel_khz);
    ESP_RETURN_ON_FALSE(timings->fps > 0, ESP_ERR_INVALID_RESPONSE, ctx->log_tag,
                        "frame rate below 1 Hz");
    return ESP_OK;
}

esp_err_t lt7911exs_get_lane_bps(jetkvm_hdmi_bridge_t *ctx, uint32_t *lane_bps)
{
    uint8_t raw[3] = { 0 };
    ESP_RETURN_ON_ERROR(lt7911exs_read(LT_BANK_STATUS, LT_E0_BYTE_CLOCK, raw, sizeof(raw)),
                        ctx->log_tag, "byte clock read failed");
    const uint32_t byte_khz = ((uint32_t)raw[0] << 16) | ((uint32_t)raw[1] << 8) | raw[2];
    ESP_RETURN_ON_FALSE(byte_khz >= 10000 && byte_khz <= 187500, ESP_ERR_INVALID_RESPONSE,
                        ctx->log_tag, "byte clock %" PRIu32 " kHz out of range", byte_khz);
    *lane_bps = byte_khz * 8000;
    return ESP_OK;
}

static bool s_causes_stuck;
static uint8_t s_stuck_causes;

/* The firmware pulls the interrupt line low after it has published a change
 * of its status: receiver or transmitter state, the source-present flag, or
 * a video, audio or HDR event with its data. */
bool lt7911exs_wait_event(jetkvm_hdmi_bridge_t *ctx, uint32_t timeout_ms)
{
    (void)ctx;
    lt_int_arm();
    const int64_t until_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    if (s_causes_stuck) {
        (void)lt_int_wait(0);
        for (;;) {
            const int64_t left_us = until_us - esp_timer_get_time();
            if (left_us <= 0) {
                return false;
            }
            vTaskDelay(pdMS_TO_TICKS(left_us > LT_INT_POLL_US ? LT_INT_POLL_US / 1000
                                                               : left_us / 1000 + 1));
            uint8_t causes = 0;
            if (lt7911exs_read(LT_BANK_STATUS, LT_E0_INT, &causes, 1) == ESP_OK &&
                (causes & (uint8_t)~s_stuck_causes) != 0) {
                return true;
            }
        }
    }
    /* The line is low for as long as a cause is pending, so an edge that
     * came before this call is not lost. */
    if (lt_int_pending()) {
        (void)lt_int_wait(0);
        return true;
    }
    /* In steps of the cause register's poll interval: the driver does not
     * depend on the interrupt line. */
    for (;;) {
        uint8_t causes = 0;
        if (lt7911exs_read(LT_BANK_STATUS, LT_E0_INT, &causes, 1) == ESP_OK && causes != 0) {
            return true;
        }
        const int64_t left_us = until_us - esp_timer_get_time();
        if (left_us <= 0) {
            return false;
        }
        const uint32_t step_ms = left_us > LT_INT_POLL_US ? LT_INT_POLL_US / 1000
                                                          : (uint32_t)(left_us / 1000) + 1U;
        if (lt_int_wait(step_ms)) {
            return true;
        }
    }
}

static bool lt_edid_restore(jetkvm_hdmi_bridge_t *ctx)
{
    return s_restore_pending && lt_edid_present(ctx, "(again, bridge restarted)") == ESP_OK;
}

/* Takes the pending interrupt causes from the firmware. They are cleared
 * before the caller reads the status they refer to, so that a change after
 * this point raises the line again. */
bool lt7911exs_take_events(jetkvm_hdmi_bridge_t *ctx)
{
    /* The interrupt line says at once that causes are pending. The cause
     * register is read at LT_INT_POLL_US intervals as well, so the driver
     * does not depend on the line. */
    static int64_t next_poll_us;
    const int64_t now_us = esp_timer_get_time();
    lt_int_arm();
    const bool pending = lt_int_pending();
    if ((!pending || s_causes_stuck) && now_us < next_poll_us) {
        return false;
    }
    next_poll_us = now_us + LT_INT_POLL_US;
    /* The interface id sits next to the causes. Nothing documents these
     * registers as free for the firmware's use; an id that is not the one
     * found at the start means that something else writes there, and the
     * causes beside it are then not to be trusted. A firmware that is just
     * starting shows no id for a moment, so one odd reading is let pass. */
    static uint8_t odd_id;
    static bool odd_id_logged;
    uint8_t block[2] = { 0 };
    _Static_assert(LT_E0_INT == LT_E0_IF_ID + 1, "id and causes are read as one block");
    if (lt7911exs_read(LT_BANK_STATUS, LT_E0_IF_ID, block, sizeof(block)) != ESP_OK) {
        s_causes_stuck = pending;
        s_stuck_causes = 0xff;
        return false;
    }
    if (s_interface != 0 && block[0] != (uint8_t)(LT_IF_ID | s_interface)) {
        if (block[0] == odd_id && !odd_id_logged) {
            odd_id_logged = true;
            ESP_LOGE(ctx->log_tag, "bridge interface id reads 0x%02x, expected 0x%02x", block[0],
                     LT_IF_ID | s_interface);
        }
        s_causes_stuck = block[0] == odd_id;
        s_stuck_causes = 0xff;
        odd_id = block[0];
        return false;
    }
    odd_id = (uint8_t)(LT_IF_ID | s_interface);
    odd_id_logged = false;
    const uint8_t causes = block[1];
    if (causes == 0) {
        s_causes_stuck = pending;
        s_stuck_causes = 0;
        return lt_edid_restore(ctx);
    }
    const bool restarted = (causes & LT_INT_RESTART) != 0;
    if (restarted) {
        ESP_LOGW(ctx->log_tag, "bridge firmware started");
        lt7911exs_input_bridge_reset();
        lt_read_interface(ctx->log_tag);
        /* What the host had written is gone with the restart: the firmware
         * is back on its built-in EDID, which the source may have read
         * already. */
        s_tx_config = 0;
        s_pulse_owed = false;
        s_restore_pending = s_edid_size != 0;
    }
    const esp_err_t cleared = lt7911exs_command(LT_CMD_INT_CLEAR, causes);
    s_causes_stuck = cleared != ESP_OK;
    s_stuck_causes = causes;
    ESP_LOGI(ctx->log_tag, "bridge interrupt causes 0x%02x%s%s%s%s%s%s: %s", causes,
             (causes & LT_INT_RX_STATE) ? " rx" : "", (causes & LT_INT_TX_STATE) ? " tx" : "",
             (causes & LT_INT_STATUS) ? " status" : "", (causes & LT_INT_VIDEO) ? " video" : "",
             (causes & LT_INT_AUDIO) ? " audio" : "", (causes & LT_INT_HDR) ? " hdr" : "",
             esp_err_to_name(cleared));
    (void)lt_edid_restore(ctx);
    return true;
}

void lt7911exs_log_signal_status(jetkvm_hdmi_bridge_t *ctx)
{
    uint8_t info[LT_E0_INFO_LEN] = { 0 };
    uint8_t tail[6] = { 0 };
    if (lt7911exs_read(LT_BANK_STATUS, LT_E0_INFO, info, sizeof(info)) != ESP_OK ||
        lt7911exs_read(LT_BANK_STATUS, LT_E0_LANES, tail, sizeof(tail)) != ESP_OK) {
        ESP_LOGW(ctx->log_tag, "bridge status read failed");
        return;
    }
    ESP_LOGI(ctx->log_tag,
             "bridge: rx_state=%u tx_state=%u event=0x%02x pclk=%ukHz de=%ux%u "
             "frame=%ux%u lanes=%u detached=%d int=%d edges=%" PRIu32,
             tail[4], tail[5], info[0],
             (unsigned)((info[1] << 16) | (info[2] << 8) | info[3]),
             (unsigned)((info[8] << 8) | info[9]), (unsigned)((info[10] << 8) | info[11]),
             (unsigned)((info[4] << 8) | info[5]), (unsigned)((info[6] << 8) | info[7]),
             tail[0], lt7911exs_input_withdrawn(), lt_int_level(), lt_int_edges());
}
