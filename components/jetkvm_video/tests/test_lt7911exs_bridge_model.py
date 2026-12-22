#!/usr/bin/env python3
from pathlib import Path
import subprocess
import tempfile

components = Path(__file__).resolve().parents[2]
bridge = components / "jetkvm_hdmi_bridge"

headers = {
    "esp_err.h": r'''
#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_TIMEOUT 0x107
#define ESP_ERR_INVALID_RESPONSE 0x108
#define ESP_ERR_INVALID_CRC 0x109
static inline const char *esp_err_to_name(esp_err_t error) { (void)error; return "error"; }
#define ESP_ERROR_CHECK(x) do { if ((x) != ESP_OK) { __builtin_trap(); } } while (0)
''',
    "esp_log.h": r'''
#pragma once
#include <stdio.h>
#define ESP_LOGE(tag, ...) do { (void)(tag); if (0) { printf(__VA_ARGS__); } } while (0)
#define ESP_LOGW ESP_LOGE
#define ESP_LOGI ESP_LOGE
''',
    "esp_check.h": r'''
#pragma once
#include "esp_err.h"
#include "esp_log.h"
#define ESP_RETURN_ON_ERROR(x, tag, ...) do { \
    esp_err_t err_rc_ = (x); \
    if (err_rc_ != ESP_OK) { ESP_LOGE(tag, __VA_ARGS__); return err_rc_; } } while (0)
#define ESP_RETURN_ON_FALSE(a, error, tag, ...) do { \
    if (!(a)) { ESP_LOGE(tag, __VA_ARGS__); return (error); } } while (0)
''',
    "esp_attr.h": "#pragma once\n#define IRAM_ATTR\n",
    "nvs.h": r'''
#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle);
esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value);
esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value);
esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key);
esp_err_t nvs_commit(nvs_handle_t handle);
void nvs_close(nvs_handle_t handle);
''',
    "esp_timer.h": "#pragma once\n#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
    "esp_rom_sys.h": "#pragma once\n#include <stdint.h>\nvoid esp_rom_delay_us(uint32_t us);\n",
    "esp_cam_ctlr_csi.h": "#pragma once\ntypedef int mipi_csi_phy_clock_source_t;\n",
    "freertos/FreeRTOS.h": r'''
#pragma once
#include <stdint.h>
typedef int BaseType_t;
typedef uint32_t TickType_t;
#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portYIELD_FROM_ISR()
''',
    "freertos/task.h": "#pragma once\n#include \"freertos/FreeRTOS.h\"\nvoid vTaskDelay(TickType_t ticks);\n",
    "freertos/semphr.h": r'''
#pragma once
#include "freertos/FreeRTOS.h"
typedef struct model_semaphore *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateBinary(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks);
BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t semaphore, BaseType_t *woken);
''',
    "driver/gpio.h": r'''
#pragma once
#include <stdint.h>
#include "esp_err.h"
#define GPIO_MODE_INPUT 1
#define GPIO_PULLUP_ENABLE 1
#define GPIO_PULLDOWN_DISABLE 0
#define GPIO_INTR_NEGEDGE 2
typedef struct {
    uint64_t pin_bit_mask;
    int mode;
    int pull_up_en;
    int pull_down_en;
    int intr_type;
} gpio_config_t;
esp_err_t gpio_config(const gpio_config_t *config);
esp_err_t gpio_install_isr_service(int flags);
esp_err_t gpio_isr_handler_add(int pin, void (*handler)(void *), void *arg);
esp_err_t gpio_intr_enable(int pin);
esp_err_t gpio_intr_disable(int pin);
esp_err_t gpio_set_level(int pin, int level);
int gpio_get_level(int pin);
''',
    "driver/i2c_master.h": r'''
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct model_bus *i2c_master_bus_handle_t;
typedef struct model_device *i2c_master_dev_handle_t;
#define I2C_ADDR_BIT_LEN_7 0
typedef struct {
    int dev_addr_length;
    uint16_t device_address;
    uint32_t scl_speed_hz;
} i2c_device_config_t;
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                    i2c_master_dev_handle_t *device);
esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address, int timeout_ms);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t device, const uint8_t *data, size_t len,
                              int timeout_ms);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device, const uint8_t *write,
                                      size_t write_len, uint8_t *read, size_t read_len,
                                      int timeout_ms);
''',
    "driver/isp.h": "#pragma once\ntypedef struct model_isp *isp_proc_handle_t;\n",
    "model.h": r'''
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MODEL_ALWAYS (-1)

typedef struct {
    bool withdrawn;
    unsigned edid_blocks;
    uint8_t edid[256];
    unsigned offered_edid_blocks;
    uint8_t offered_edid[256];
    uint8_t causes;
} model_firmware_t;

extern model_firmware_t model_firmware;
extern unsigned model_resets;
extern unsigned model_host_access_opens;
extern bool model_int_held_low;

typedef enum { SLOT_BLANK, SLOT_IMAGE, SLOT_OTHER_IMAGE } model_slot_t;
void model_power_on(model_slot_t slot, bool firmware_publishes_id);
void model_firmware_restart(void);
void model_raise_cause_in(uint8_t causes, uint32_t ms);
void model_fail_writes(uint8_t reg, int value, int count);
void model_fail_writes_later(uint8_t reg, int value, int skip, int count);
void model_fail_writes_once_written(uint8_t reg, uint8_t value);
void model_fail_reads(uint8_t reg, int count);
typedef enum { OUTPUT_NO_VIDEO, OUTPUT_FOLLOWS_ENABLE, OUTPUT_STAYS_ON } model_output_t;
void model_output(model_output_t output);
void model_mute_command(uint8_t command, int argument, int count);
void model_answer_command(uint8_t command, uint8_t result, int count);
void model_lose_answer(uint8_t command, int count);
void model_bad_flash_byte(uint32_t address, int count);
bool model_host_access(void);
bool model_firmware_runs(void);
bool model_slot_holds_image(void);
bool model_slot_has_image_crc(void);
bool model_slot_boots(void);
int64_t model_now_ms(void);
''',
}

# The bridge as the driver sees it: the registers of bank E0, the host
# interface of firmware/README.md, the flash behind the flash controller,
# RESETN and the interrupt line. The flash is NOR: a program clears bits and
# an erase sets them. The firmware runs LT_BOOT_MS after RESETN went high
# when the CRC at the end of slot 0 matches the slot, and it is stopped while
# E0:EE is set. A chip reset clears E0:EE.
model = r'''
#include <assert.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "lt7911exs_regs.h"
#include "tc358743_regs.h"
#include "model.h"

__asm__(".section .rodata\n"
        ".global " IMAGE_SYMBOL "_start\n" IMAGE_SYMBOL "_start:\n"
        ".incbin \"" IMAGE_PATH "\"\n"
        ".global " IMAGE_SYMBOL "_end\n" IMAGE_SYMBOL "_end:\n"
        ".text\n");
extern const uint8_t image_start[] __asm__(IMAGE_SYMBOL "_start");
extern const uint8_t image_end[] __asm__(IMAGE_SYMBOL "_end");

#define FLASH_SIZE 0x80000U
#define SLOT_SIZE 0x10000U
#define I2C_TRANSFER_US 300

model_firmware_t model_firmware;
unsigned model_resets;
unsigned model_host_access_opens;
bool model_int_held_low;

static uint8_t flash[FLASH_SIZE];
static uint8_t regs[256];
static uint8_t bank;
static int64_t now_us;
static int rst_level;
static int64_t boot_at_us;
static bool chip_answers;
static bool firmware_runs;
static bool firmware_publishes_id;
static uint8_t staged_edid[256];
static uint8_t command_result;
static uint8_t ack_seq;
static uint8_t published_crc[4];
static int64_t cause_at_us;
static uint8_t cause_due;

static bool write_enabled;
static uint32_t program_address;
static uint8_t program_fifo[32];
static size_t program_fill;
static uint8_t read_fifo[32];
static size_t read_fill, read_pos;

static struct {
    uint8_t reg;
    int value;
    int skip;
    int count;
    bool waits;
    uint8_t wait_reg;
    uint8_t wait_value;
} fail_write;
static struct { uint8_t reg; int count; } fail_read;
static model_output_t output;
static struct { uint8_t command; int argument; int count; } mute;
static struct { uint8_t command; uint8_t result; int count; } answer;
static struct { uint8_t command; int count; } lost_answer;
static struct { uint32_t address; int count; } bad_byte;

static void (*isr)(void *);
static bool isr_enabled;
static int int_level = 1;
static struct model_semaphore { bool given; } semaphore;
static struct model_device { int unused; } the_device;

static bool take(int *count)
{
    if (*count == 0) {
        return false;
    }
    if (*count > 0) {
        --*count;
    }
    return true;
}

static uint32_t slot_crc(void)
{
    uint32_t crc = 0xffffffffU;
    for (size_t word = 0; word < SLOT_SIZE - 4U; word += 4) {
        for (int byte = 3; byte >= 0; --byte) {
            crc ^= (uint32_t)flash[word + (size_t)byte] << 24;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 0x80000000U) ? (crc << 1) ^ 0x04c11db7U : crc << 1;
            }
        }
    }
    return crc;
}

static uint32_t slot_stored_crc(void)
{
    const uint8_t *tail = &flash[SLOT_SIZE - 4U];
    return (uint32_t)tail[0] | (uint32_t)tail[1] << 8 | (uint32_t)tail[2] << 16 |
           (uint32_t)tail[3] << 24;
}

static bool slot_is_image(void)
{
    const size_t size = (size_t)(image_end - image_start);
    if (memcmp(flash, image_start, size) != 0) {
        return false;
    }
    for (size_t at = size; at < SLOT_SIZE - 4U; ++at) {
        if (flash[at] != 0xff) {
            return false;
        }
    }
    return true;
}

bool model_slot_holds_image(void)
{
    return slot_is_image() && slot_stored_crc() == slot_crc();
}

bool model_slot_boots(void)
{
    return slot_stored_crc() == slot_crc();
}

bool model_slot_has_image_crc(void)
{
    uint8_t kept[SLOT_SIZE];
    memcpy(kept, flash, SLOT_SIZE);
    const size_t size = (size_t)(image_end - image_start);
    memset(flash, 0xff, SLOT_SIZE);
    memcpy(flash, image_start, size);
    const uint32_t image_crc = slot_crc();
    memcpy(flash, kept, SLOT_SIZE);
    return slot_stored_crc() == image_crc;
}

static void update_int(void)
{
    const int level = model_int_held_low || (firmware_runs && model_firmware.causes != 0) ? 0 : 1;
    const bool fell = int_level == 1 && level == 0;
    int_level = level;
    if (fell && isr_enabled && isr != NULL) {
        isr(NULL);
    }
}

static void firmware_start(void)
{
    firmware_runs = slot_stored_crc() == slot_crc();
    if (!firmware_runs) {
        return;
    }
    memset(&model_firmware, 0, sizeof(model_firmware));
    model_firmware.withdrawn = true;
    model_firmware.causes = LT_INT_RESTART;
    memcpy(published_crc, &flash[SLOT_SIZE - 4U], sizeof(published_crc));
    command_result = 0;
    ack_seq = 0;
    regs[LT_E0_OUTPUT_ENABLE] = 0;
    regs[LT_E0_TX_CONFIG] = 0;
}

static void chip_reset(void)
{
    chip_answers = false;
    firmware_runs = false;
    memset(regs, 0, sizeof(regs));
    write_enabled = false;
    program_fill = 0;
}

static void advance(int64_t us)
{
    now_us += us;
    if (rst_level && boot_at_us >= 0 && now_us >= boot_at_us) {
        boot_at_us = -1;
        chip_answers = true;
        firmware_publishes_id = true;
        firmware_start();
    }
    if (cause_due != 0 && now_us >= cause_at_us) {
        if (firmware_runs && !regs[LT_E0_HOST_ACCESS]) {
            model_firmware.causes |= cause_due;
        }
        cause_due = 0;
    }
    update_int();
}

void model_power_on(model_slot_t slot, bool publishes_id)
{
    memset(flash, 0xff, sizeof(flash));
    if (slot != SLOT_BLANK) {
        memcpy(flash, image_start, (size_t)(image_end - image_start));
        if (slot == SLOT_OTHER_IMAGE) {
            flash[0x100] ^= 0x01;
        }
        const uint32_t crc = slot_crc();
        for (int byte = 0; byte < 4; ++byte) {
            flash[SLOT_SIZE - 4U + (size_t)byte] = (uint8_t)(crc >> (8 * byte));
        }
    }
    chip_reset();
    rst_level = 1;
    boot_at_us = -1;
    chip_answers = true;
    firmware_start();
    firmware_publishes_id = publishes_id;
    update_int();
}

void model_firmware_restart(void)
{
    firmware_start();
    update_int();
}

void model_raise_cause_in(uint8_t causes, uint32_t ms)
{
    cause_due = causes;
    cause_at_us = now_us + (int64_t)ms * 1000;
}

void model_fail_writes_later(uint8_t reg, int value, int skip, int count)
{
    fail_write.reg = reg;
    fail_write.value = value;
    fail_write.skip = skip;
    fail_write.count = count;
    fail_write.waits = false;
}

void model_fail_writes(uint8_t reg, int value, int count)
{
    model_fail_writes_later(reg, value, 0, count);
}

void model_fail_writes_once_written(uint8_t reg, uint8_t value)
{
    fail_write.waits = true;
    fail_write.wait_reg = reg;
    fail_write.wait_value = value;
}

void model_fail_reads(uint8_t reg, int count)
{
    fail_read.reg = reg;
    fail_read.count = count;
}

void model_output(model_output_t value)
{
    output = value;
}

void model_mute_command(uint8_t command, int argument, int count)
{
    mute.command = command;
    mute.argument = argument;
    mute.count = count;
}

void model_answer_command(uint8_t command, uint8_t result, int count)
{
    answer.command = command;
    answer.result = result;
    answer.count = count;
}

void model_lose_answer(uint8_t command, int count)
{
    lost_answer.command = command;
    lost_answer.count = count;
}

/* One key of the Mini's storage. It is on the Mini, so it outlasts the
 * power of the bridge. */
static struct { bool stored; bool pending_stored; uint8_t value; uint8_t pending; } nvs_key;

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    (void)name;
    (void)mode;
    *handle = 1;
    nvs_key.pending_stored = nvs_key.stored;
    nvs_key.pending = nvs_key.value;
    return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value)
{
    (void)handle;
    (void)key;
    if (!nvs_key.stored) {
        return ESP_FAIL;
    }
    *value = nvs_key.value;
    return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value)
{
    (void)handle;
    (void)key;
    nvs_key.pending_stored = true;
    nvs_key.pending = value;
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    (void)handle;
    (void)key;
    nvs_key.pending_stored = false;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    (void)handle;
    nvs_key.stored = nvs_key.pending_stored;
    nvs_key.value = nvs_key.pending;
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle)
{
    (void)handle;
}

void model_bad_flash_byte(uint32_t address, int count)
{
    bad_byte.address = address;
    bad_byte.count = count;
}

bool model_host_access(void)
{
    return regs[LT_E0_HOST_ACCESS] != 0;
}

bool model_firmware_runs(void)
{
    return firmware_runs && !regs[LT_E0_HOST_ACCESS];
}

int64_t model_now_ms(void)
{
    return now_us / 1000;
}

static bool edid_checksums_good(unsigned blocks)
{
    for (unsigned block = 0; block < blocks; ++block) {
        uint8_t sum = 0;
        for (size_t i = 0; i < 128; ++i) {
            sum += staged_edid[block * 128U + i];
        }
        if (sum != 0) {
            return false;
        }
    }
    return true;
}

static uint8_t run_command(uint8_t command, uint8_t argument)
{
    switch (command) {
    case LT_CMD_INPUT_OFFER:
        if (argument > 1) {
            return 2;
        }
        if (argument == 1 && model_firmware.withdrawn) {
            model_firmware.offered_edid_blocks = model_firmware.edid_blocks;
            memcpy(model_firmware.offered_edid, model_firmware.edid, sizeof(model_firmware.edid));
        }
        model_firmware.withdrawn = argument == 0;
        return 0;
    case LT_CMD_INT_CLEAR:
        model_firmware.causes &= (uint8_t)~argument;
        return 0;
    case LT_CMD_EDID_WRITE:
        if (argument > 15) {
            return 2;
        }
        memcpy(&staged_edid[argument * 16U], &regs[LT_E0_EDID_WINDOW], 16);
        return 0;
    case LT_CMD_EDID_USE:
        if (argument > 2 || !edid_checksums_good(argument)) {
            return 2;
        }
        if (argument == model_firmware.edid_blocks &&
            memcmp(staged_edid, model_firmware.edid, argument * 128U) == 0) {
            return LT_RESULT_UNCHANGED;
        }
        model_firmware.edid_blocks = argument;
        memset(model_firmware.edid, 0, sizeof(model_firmware.edid));
        memcpy(model_firmware.edid, staged_edid, argument * 128U);
        return 0;
    case LT_CMD_TX_CONFIGURE:
        return 0;
    case LT_CMD_INPUT_RESTART:
        return CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_TYPEC ? 0 : 1;
    default:
        return 1;
    }
}

static void flash_program(const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        const uint32_t at = (program_address + (uint32_t)i) % FLASH_SIZE;
        uint8_t value = data[i];
        if (at == bad_byte.address && take(&bad_byte.count)) {
            value ^= 0x10;
        }
        flash[at] &= value;
    }
    program_address += (uint32_t)len;
}

static void flash_command(void)
{
    const uint32_t address = ((uint32_t)regs[0x5a] << 16 | (uint32_t)regs[0x5b] << 8 | regs[0x5c]) %
                             FLASH_SIZE;
    const uint8_t opcode = regs[0x55];
    if (regs[0x54] == 0x01 && opcode == 0x06) {
        write_enabled = true;
    } else if (regs[0x54] == 0x05 && (opcode == 0xd8 || opcode == 0x20)) {
        const uint32_t size = opcode == 0xd8 ? 0x10000U : 0x1000U;
        if (write_enabled) {
            memset(&flash[address & ~(size - 1U)], 0xff, size);
        }
        write_enabled = false;
    } else if (regs[0x54] == 0x45 && opcode == 0x03) {
        read_fill = regs[0x56] <= sizeof(read_fifo) ? regs[0x56] : sizeof(read_fifo);
        read_pos = 0;
        for (size_t i = 0; i < read_fill; ++i) {
            read_fifo[i] = flash[(address + i) % FLASH_SIZE];
        }
    }
}

static void write_reg(uint8_t reg, uint8_t value)
{
    if (reg == LT_REG_BANK) {
        bank = value;
        return;
    }
    assert(bank == LT_BANK_STATUS);
    switch (reg) {
    case LT_E0_HOST_ACCESS:
        model_host_access_opens += value != 0 && regs[reg] == 0;
        regs[reg] = value;
        return;
    case 0x51:
        if (value == 1 && regs[reg] == 0) {
            flash_command();
        }
        regs[reg] = value;
        return;
    case 0x5a:
    case 0x5b:
    case 0x5c:
        regs[reg] = value;
        program_address = (uint32_t)regs[0x5a] << 16 | (uint32_t)regs[0x5b] << 8 | regs[0x5c];
        return;
    case 0x5d:
        if (regs[0x5f] & 0x01) {
            program_fifo[program_fill++] = value;
            if (program_fill == sizeof(program_fifo)) {
                flash_program(program_fifo, program_fill);
                program_fill = 0;
            }
        }
        return;
    case 0x5f:
        if (value == 0x05) {
            flash_program(program_fifo, program_fill);
            program_fill = 0;
        } else if (value == 0x08 || value == 0x00) {
            program_fill = 0;
            read_fill = read_pos = 0;
        }
        regs[reg] = value;
        return;
    case LT_E0_CMD_SEQ:
        if (value != regs[reg] && model_firmware_runs()) {
            const uint8_t command = regs[LT_E0_CMD];
            const uint8_t argument = regs[LT_E0_CMD_ARG];
            const bool muted = command == mute.command &&
                               (mute.argument < 0 || mute.argument == argument) &&
                               take(&mute.count);
            if (!muted) {
                const uint8_t result = command == answer.command && take(&answer.count)
                                           ? answer.result : run_command(command, argument);
                if (!(command == lost_answer.command && take(&lost_answer.count))) {
                    command_result = result;
                    ack_seq = value;
                }
            }
        }
        regs[reg] = value;
        return;
    default:
        regs[reg] = value;
    }
}

static uint8_t read_reg(uint8_t reg)
{
    assert(bank == LT_BANK_STATUS);
    if (reg == 0x5e) {
        return read_pos < read_fill ? read_fifo[read_pos++] : 0xff;
    }
    if (reg == LT_E0_CMD || reg == LT_E0_CMD_SEQ || reg == LT_E0_CMD_ARG ||
        reg == LT_E0_OUTPUT_ENABLE || reg == LT_E0_TX_CONFIG || reg == LT_E0_HOST_ACCESS ||
        (reg >= LT_E0_EDID_WINDOW && reg < LT_E0_EDID_WINDOW + LT_EDID_CHUNK)) {
        return regs[reg];
    }
    if (!firmware_runs) {
        return 0;
    }
    if (reg >= LT_E0_SLOT_CRC && reg < LT_E0_SLOT_CRC + 4) {
        return published_crc[reg - LT_E0_SLOT_CRC];
    }
    switch (reg) {
    case LT_E0_IF_ID:
        return firmware_publishes_id ? (uint8_t)(LT_IF_ID | LT_IF_VERSION) : 0;
    case LT_E0_INT:
        return model_firmware.causes;
    case LT_E0_ACK_SEQ:
        return ack_seq;
    case LT_E0_TX_STATE:
        if (output == OUTPUT_NO_VIDEO) {
            return 0;
        }
        return output == OUTPUT_STAYS_ON || regs[LT_E0_OUTPUT_ENABLE] ? LT_TX_STATE_RUN
                                                                      : LT_TX_STATE_WAIT_OUTPUT;
    case LT_E0_STATUS:
        return (uint8_t)(command_result | (model_firmware.withdrawn ? LT_STATUS_INPUT_WITHDRAWN : 0) |
                         (CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_HDMI ? LT_STATUS_INPUT_HDMI : 0));
    default:
        return 0;
    }
}

int64_t esp_timer_get_time(void)
{
    return now_us;
}

void esp_rom_delay_us(uint32_t us)
{
    advance(us);
}

void vTaskDelay(TickType_t ticks)
{
    for (TickType_t ms = 0; ms < ticks; ++ms) {
        advance(1000);
    }
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    return &semaphore;
}

BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t handle, BaseType_t *woken)
{
    handle->given = true;
    *woken = pdFALSE;
    return pdTRUE;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t handle, TickType_t ticks)
{
    for (TickType_t ms = 0; !handle->given && ms < ticks; ++ms) {
        advance(1000);
    }
    const bool given = handle->given;
    handle->given = false;
    return given ? pdTRUE : pdFALSE;
}

esp_err_t gpio_config(const gpio_config_t *config)
{
    (void)config;
    return ESP_OK;
}

esp_err_t gpio_install_isr_service(int flags)
{
    (void)flags;
    return ESP_OK;
}

esp_err_t gpio_isr_handler_add(int pin, void (*handler)(void *), void *arg)
{
    (void)arg;
    assert(pin == TC358743_INT);
    isr = handler;
    isr_enabled = true;
    return ESP_OK;
}

esp_err_t gpio_intr_enable(int pin)
{
    assert(pin == TC358743_INT);
    isr_enabled = true;
    return ESP_OK;
}

esp_err_t gpio_intr_disable(int pin)
{
    assert(pin == TC358743_INT);
    isr_enabled = false;
    return ESP_OK;
}

int gpio_get_level(int pin)
{
    assert(pin == TC358743_INT);
    update_int();
    return int_level;
}

esp_err_t gpio_set_level(int pin, int level)
{
    assert(pin == TC358743_RST);
    if (rst_level && !level) {
        model_resets++;
        chip_reset();
        boot_at_us = -1;
    }
    if (!rst_level && level) {
        boot_at_us = now_us + LT_BOOT_MS * 1000;
    }
    rst_level = level;
    update_int();
    return ESP_OK;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                    i2c_master_dev_handle_t *device)
{
    (void)bus;
    assert(config->device_address == LT7911EXS_I2C_ADDR);
    *device = &the_device;
    return ESP_OK;
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address, int timeout_ms)
{
    (void)bus;
    (void)timeout_ms;
    advance(I2C_TRANSFER_US);
    return address == LT7911EXS_I2C_ADDR && chip_answers ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t device, const uint8_t *data, size_t len,
                              int timeout_ms)
{
    (void)device;
    (void)timeout_ms;
    advance(I2C_TRANSFER_US);
    if (!chip_answers) {
        return ESP_FAIL;
    }
    if (fail_write.waits) {
        fail_write.waits = !(len >= 2 && data[0] == fail_write.wait_reg &&
                             data[1] == fail_write.wait_value);
    } else if (len >= 2 && data[0] == fail_write.reg &&
               (fail_write.value < 0 || fail_write.value == data[1])) {
        if (fail_write.skip > 0) {
            fail_write.skip--;
        } else if (take(&fail_write.count)) {
            return ESP_FAIL;
        }
    }
    for (size_t i = 1; i < len; ++i) {
        write_reg(data[0] == 0x5d ? data[0] : (uint8_t)(data[0] + i - 1), data[i]);
    }
    update_int();
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device, const uint8_t *write,
                                      size_t write_len, uint8_t *read, size_t read_len,
                                      int timeout_ms)
{
    (void)device;
    (void)timeout_ms;
    assert(write_len == 1);
    advance(I2C_TRANSFER_US);
    if (!chip_answers) {
        return ESP_FAIL;
    }
    if (write[0] == fail_read.reg && take(&fail_read.count)) {
        return ESP_FAIL;
    }
    for (size_t i = 0; i < read_len; ++i) {
        read[i] = read_reg(write[0] == 0x5e ? write[0] : (uint8_t)(write[0] + i));
    }
    return ESP_OK;
}
'''

scenarios = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jetkvm_hdmi_bridge.h"
#include "lt7911exs_internal.h"
#include "lt7911exs_regs.h"
#include "model.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #condition); \
        exit(1); \
    } } while (0)

static jetkvm_hdmi_bridge_t ctx = {.log_tag = "test"};
static uint8_t edid_a[256], edid_b[256];

static void make_edid(uint8_t *edid, uint8_t seed)
{
    for (size_t block = 0; block < 2; ++block) {
        uint8_t sum = 0;
        for (size_t i = 0; i < 127; ++i) {
            edid[block * 128 + i] = (uint8_t)(seed + block * 31 + i * 7);
            sum += edid[block * 128 + i];
        }
        edid[block * 128 + 127] = (uint8_t)-sum;
    }
}

static p4_edid_descriptor_t descriptor(const uint8_t *edid)
{
    return (p4_edid_descriptor_t){.bytes = edid, .size = 256, .label = "test"};
}

static bool firmware_uses(const uint8_t *edid)
{
    return model_firmware.edid_blocks == 2 && memcmp(model_firmware.edid, edid, 256) == 0;
}

static bool source_was_offered(const uint8_t *edid)
{
    return !model_firmware.withdrawn && model_firmware.offered_edid_blocks == 2 &&
           memcmp(model_firmware.offered_edid, edid, 256) == 0;
}

static void start_bridge(void)
{
    make_edid(edid_a, 1);
    make_edid(edid_b, 2);
    model_power_on(SLOT_IMAGE, true);
    lt7911exs_attach(&ctx);
    CHECK(lt7911exs_probe_chip(&ctx) == ESP_OK);
    CHECK(model_resets == 0 && model_host_access_opens == 0);
}

static void set_up_bridge(void)
{
    start_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_a);
    CHECK(lt7911exs_initial_setup(&ctx, 27000000, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_a));
    (void)lt7911exs_take_events(&ctx);
    CHECK(model_firmware.causes == 0 && source_was_offered(edid_a));
}

static void serve_events(unsigned passes)
{
    for (unsigned pass = 0; pass < passes; ++pass) {
        (void)lt7911exs_wait_event(&ctx, 1000);
        (void)lt7911exs_take_events(&ctx);
    }
}

static void failed_offer_is_reported(void)
{
    set_up_bridge();
    CHECK(lt7911exs_set_hpd_output(&ctx, false) == ESP_OK);
    CHECK(model_firmware.withdrawn);
    model_mute_command(LT_CMD_INPUT_OFFER, 1, 1);
    const esp_err_t first = lt7911exs_set_hpd_output(&ctx, true);
    CHECK(model_firmware.withdrawn);
    CHECK(first != ESP_OK);
    CHECK(lt7911exs_set_hpd_output(&ctx, true) == ESP_OK);
    CHECK(source_was_offered(edid_a));
}

static void status_not_read_at_the_start_still_gets_the_offer(void)
{
    make_edid(edid_a, 1);
    model_power_on(SLOT_IMAGE, true);
    /* The bridge ran through a restart of the Mini, with the EDID in use and
     * the input withdrawn. */
    model_firmware.causes = 0;
    model_firmware.edid_blocks = 2;
    memcpy(model_firmware.edid, edid_a, sizeof(edid_a));
    lt7911exs_attach(&ctx);
    model_fail_reads(LT_E0_STATUS, 1);
    CHECK(lt7911exs_probe_chip(&ctx) == ESP_OK);
    const p4_edid_descriptor_t edid = descriptor(edid_a);
    CHECK(lt7911exs_initial_setup(&ctx, 27000000, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_a));
}

static void withdrawal_taken_without_an_answer_is_followed_by_the_offer(void)
{
    set_up_bridge();
    model_lose_answer(LT_CMD_INPUT_OFFER, 1);
    CHECK(lt7911exs_input_advertise("test", false) != ESP_OK);
    CHECK(model_firmware.withdrawn);
    CHECK(lt7911exs_input_advertise("test", true) == ESP_OK);
    CHECK(!model_firmware.withdrawn);
}

static void output_that_stays_on_fails_the_stop(void)
{
    set_up_bridge();
    model_output(OUTPUT_FOLLOWS_ENABLE);
    CHECK(lt7911exs_enable_stream(&ctx, true) == ESP_OK);
    CHECK(lt7911exs_enable_stream(&ctx, false) == ESP_OK);
    CHECK(lt7911exs_enable_stream(&ctx, true) == ESP_OK);
    model_output(OUTPUT_STAYS_ON);
    CHECK(lt7911exs_enable_stream(&ctx, false) != ESP_OK);
}

static void stop_without_an_answer_is_no_error(void)
{
    set_up_bridge();
    model_output(OUTPUT_FOLLOWS_ENABLE);
    CHECK(lt7911exs_enable_stream(&ctx, true) == ESP_OK);
    model_fail_reads(LT_E0_TX_STATE, MODEL_ALWAYS);
    CHECK(lt7911exs_enable_stream(&ctx, false) == ESP_OK);
}

static void failed_edid_at_setup_is_reported(void)
{
    start_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_a);
    model_fail_writes(LT_E0_EDID_WINDOW, MODEL_ALWAYS, 1);
    CHECK(lt7911exs_initial_setup(&ctx, 27000000, &edid) != ESP_OK);
    CHECK(lt7911exs_initial_setup(&ctx, 27000000, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_a));
}

static void offer_left_over_is_made_with_the_same_edid(void)
{
    set_up_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_b);
    model_mute_command(LT_CMD_INPUT_OFFER, 1, 1);
    CHECK(lt7911exs_program_edid(&ctx, &edid) != ESP_OK);
    CHECK(firmware_uses(edid_b) && model_firmware.withdrawn);
    CHECK(lt7911exs_program_edid(&ctx, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_b));
}

static void withdrawal_left_over_is_made_with_the_same_edid(void)
{
    set_up_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_b);
    model_mute_command(LT_CMD_INPUT_OFFER, 0, 1);
    CHECK(lt7911exs_program_edid(&ctx, &edid) != ESP_OK);
    CHECK(firmware_uses(edid_b) && source_was_offered(edid_a));
    CHECK(lt7911exs_program_edid(&ctx, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_b));
}

static void edid_taken_without_an_answer_still_gets_the_withdrawal(void)
{
    set_up_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_b);
    model_lose_answer(LT_CMD_EDID_USE, 1);
    CHECK(lt7911exs_program_edid(&ctx, &edid) != ESP_OK);
    CHECK(firmware_uses(edid_b) && source_was_offered(edid_a));
    CHECK(lt7911exs_program_edid(&ctx, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_b));
}

static void edid_command_that_does_not_start_owes_no_withdrawal(void)
{
    set_up_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_a);
    model_fail_writes(LT_E0_CMD, LT_CMD_EDID_USE, 1);
    CHECK(lt7911exs_program_edid(&ctx, &edid) != ESP_OK);
    model_mute_command(LT_CMD_INPUT_OFFER, MODEL_ALWAYS, MODEL_ALWAYS);
    CHECK(lt7911exs_program_edid(&ctx, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_a));
}

static void edid_command_cut_before_its_sequence_number_owes_no_withdrawal(void)
{
    set_up_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_a);
    model_fail_writes_later(LT_REG_BANK, MODEL_ALWAYS, 1, 1);
    model_fail_writes_once_written(LT_E0_CMD, LT_CMD_EDID_USE);
    CHECK(lt7911exs_program_edid(&ctx, &edid) != ESP_OK);
    model_mute_command(LT_CMD_INPUT_OFFER, MODEL_ALWAYS, MODEL_ALWAYS);
    CHECK(lt7911exs_program_edid(&ctx, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_a));
}

static void withdrawal_by_the_caller_settles_the_one_left_over(void)
{
    set_up_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_b);
    model_mute_command(LT_CMD_INPUT_OFFER, 0, 1);
    CHECK(lt7911exs_program_edid(&ctx, &edid) != ESP_OK);
    CHECK(lt7911exs_set_hpd_output(&ctx, false) == ESP_OK);
    CHECK(lt7911exs_set_hpd_output(&ctx, true) == ESP_OK);
    CHECK(source_was_offered(edid_b));
    model_mute_command(LT_CMD_INPUT_OFFER, MODEL_ALWAYS, MODEL_ALWAYS);
    CHECK(lt7911exs_program_edid(&ctx, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_b));
}

static void edid_already_offered_leaves_the_source_alone(void)
{
    set_up_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_a);
    const int64_t before_ms = model_now_ms();
    model_mute_command(LT_CMD_INPUT_OFFER, MODEL_ALWAYS, MODEL_ALWAYS);
    CHECK(lt7911exs_program_edid(&ctx, &edid) == ESP_OK);
    CHECK(source_was_offered(edid_a));
    CHECK(model_now_ms() - before_ms < TC_HPD_LOW_MIN_MS);
}

static void restore_after_firmware_restart_is_retried(void)
{
    set_up_bridge();
    model_firmware_restart();
    model_fail_writes(LT_E0_EDID_WINDOW, MODEL_ALWAYS, 1);
    CHECK(lt7911exs_take_events(&ctx));
    CHECK(model_firmware.causes == 0);
    CHECK(model_firmware.withdrawn && !firmware_uses(edid_a));
    serve_events(3);
    CHECK(source_was_offered(edid_a));
}

static void restore_keeps_a_hidden_input_withdrawn(void)
{
    set_up_bridge();
    CHECK(lt7911exs_set_hpd_output(&ctx, false) == ESP_OK);
    model_firmware_restart();
    serve_events(3);
    CHECK(firmware_uses(edid_a));
    CHECK(model_firmware.withdrawn);
    CHECK(lt7911exs_set_hpd_output(&ctx, true) == ESP_OK);
    CHECK(source_was_offered(edid_a));
}

static void show_after_an_unseen_restart_carries_the_edid(void)
{
    set_up_bridge();
    CHECK(lt7911exs_set_hpd_output(&ctx, false) == ESP_OK);
    model_firmware_restart();
    CHECK(lt7911exs_set_hpd_output(&ctx, true) == ESP_OK);
    CHECK(source_was_offered(edid_a));
}

static void restart_is_served_by_the_setup_check_alone(void)
{
    set_up_bridge();
    const p4_edid_descriptor_t edid = descriptor(edid_b);
    CHECK(lt7911exs_program_edid(&ctx, &edid) == ESP_OK);
    model_firmware_restart();
    model_fail_writes(LT_E0_EDID_WINDOW, MODEL_ALWAYS, 1);
    for (int check = 0; check < 3; ++check) {
        bool lost = true;
        CHECK(lt7911exs_setup_lost(&ctx, &lost) == ESP_OK && !lost);
        vTaskDelay(1000);
    }
    CHECK(source_was_offered(edid_b));
}

static void offer_before_the_restore_carries_the_edid(void)
{
    set_up_bridge();
    CHECK(lt7911exs_set_hpd_output(&ctx, false) == ESP_OK);
    model_firmware_restart();
    model_fail_writes(LT_E0_EDID_WINDOW, MODEL_ALWAYS, 1);
    CHECK(lt7911exs_take_events(&ctx));
    CHECK(!firmware_uses(edid_a));
    CHECK(lt7911exs_set_hpd_output(&ctx, true) == ESP_OK);
    CHECK(source_was_offered(edid_a));
}

static unsigned passes_in_ten_seconds(void)
{
    const int64_t start_ms = model_now_ms();
    unsigned passes = 0;
    while (model_now_ms() - start_ms < 10000 && passes < 5000) {
        (void)lt7911exs_take_events(&ctx);
        (void)lt7911exs_wait_event(&ctx, 1000);
        passes++;
    }
    return passes;
}

static void interrupt_line_held_low_does_not_spin(void)
{
    set_up_bridge();
    model_int_held_low = true;
    CHECK(passes_in_ten_seconds() <= 50);
}

static void causes_that_stay_do_not_spin(void)
{
    set_up_bridge();
    model_answer_command(LT_CMD_INT_CLEAR, 1, MODEL_ALWAYS);
    model_raise_cause_in(LT_INT_VIDEO, 0);
    CHECK(passes_in_ten_seconds() <= 50);
    CHECK(model_firmware.causes == LT_INT_VIDEO);

    model_raise_cause_in(LT_INT_RX_STATE, 300);
    int64_t before_ms = model_now_ms();
    CHECK(lt7911exs_wait_event(&ctx, 1000));
    CHECK(model_now_ms() - before_ms < 600);
    CHECK(model_firmware.causes == (LT_INT_VIDEO | LT_INT_RX_STATE));
    CHECK(passes_in_ten_seconds() <= 50);

    model_answer_command(LT_CMD_INT_CLEAR, 1, 0);
    serve_events(2);
    CHECK(model_firmware.causes == 0);
    model_raise_cause_in(LT_INT_VIDEO, 300);
    before_ms = model_now_ms();
    CHECK(lt7911exs_wait_event(&ctx, 1000));
    CHECK(model_now_ms() - before_ms < 600 && model_firmware.causes == LT_INT_VIDEO);
}

static void event_ends_the_wait(void)
{
    set_up_bridge();
    int64_t before_ms = model_now_ms();
    CHECK(!lt7911exs_wait_event(&ctx, 1000));
    CHECK(model_now_ms() - before_ms >= 1000);

    model_raise_cause_in(LT_INT_VIDEO, 300);
    before_ms = model_now_ms();
    CHECK(lt7911exs_wait_event(&ctx, 1000));
    CHECK(model_now_ms() - before_ms < 600 && model_firmware.causes == LT_INT_VIDEO);
    CHECK(lt7911exs_take_events(&ctx));
    CHECK(model_firmware.causes == 0);
}

static void blank_slot_is_programmed(void)
{
    model_power_on(SLOT_BLANK, true);
    lt7911exs_attach(&ctx);
    CHECK(lt7911exs_probe_chip(&ctx) == ESP_OK);
    CHECK(model_slot_holds_image());
    CHECK(model_resets == 1 && model_firmware_runs() && lt7911exs_has_interface());
}

static void slot_that_reads_back_wrong_is_programmed_again(void)
{
    model_power_on(SLOT_BLANK, true);
    lt7911exs_attach(&ctx);
    model_bad_flash_byte(0x1234, 1);
    const esp_err_t probe = lt7911exs_probe_chip(&ctx);
    CHECK(model_slot_holds_image());
    CHECK(probe == ESP_OK);
    CHECK(model_firmware_runs() && lt7911exs_has_interface());
}

static void failed_firmware_write_fails_the_probe(void)
{
    model_power_on(SLOT_BLANK, true);
    lt7911exs_attach(&ctx);
    model_bad_flash_byte(0x1234, MODEL_ALWAYS);
    const esp_err_t probe = lt7911exs_probe_chip(&ctx);
    CHECK(!model_slot_holds_image());
    CHECK(probe != ESP_OK);
    CHECK(model_resets == 1 && !model_host_access());
}

static void programming_that_does_not_start_keeps_the_slot(void)
{
    model_power_on(SLOT_OTHER_IMAGE, true);
    lt7911exs_attach(&ctx);
    model_fail_writes(0x54, 0x05, 1);
    const esp_err_t probe = lt7911exs_probe_chip(&ctx);
    CHECK(model_slot_boots() && model_firmware_runs());
    CHECK(probe != ESP_OK);
    bool reset = false;
    CHECK(lt7911exs_firmware_sync("test", &reset) == ESP_OK);
    CHECK(reset && model_slot_holds_image());
}

static void erase_after_the_last_failure_is_tried_again(void)
{
    model_power_on(SLOT_BLANK, true);
    lt7911exs_attach(&ctx);
    bool reset = false;
    model_bad_flash_byte(0x1234, MODEL_ALWAYS);
    model_fail_writes_later(0x55, 0xd8, 3, 1);
    CHECK(lt7911exs_firmware_sync("test", &reset) != ESP_OK);
    CHECK(!model_slot_has_image_crc());
}

static void slot_that_kept_its_crc_after_a_failure_is_programmed_at_the_next_start(void)
{
    model_power_on(SLOT_BLANK, true);
    lt7911exs_attach(&ctx);
    bool reset = false;
    model_bad_flash_byte(0x1234, MODEL_ALWAYS);
    model_fail_writes_later(0x55, 0xd8, 3, 3);
    CHECK(lt7911exs_firmware_sync("test", &reset) != ESP_OK);
    CHECK(model_slot_has_image_crc() && !model_slot_holds_image());

    model_bad_flash_byte(0x1234, 0);
    CHECK(lt7911exs_firmware_sync("test", &reset) == ESP_OK);
    CHECK(reset && model_slot_holds_image());
    CHECK(lt7911exs_firmware_sync("test", &reset) == ESP_OK);
    CHECK(!reset);
}

static void slot_that_failed_is_programmed_at_the_next_start(void)
{
    model_power_on(SLOT_BLANK, true);
    lt7911exs_attach(&ctx);
    bool reset = false;
    model_bad_flash_byte(0x1234, MODEL_ALWAYS);
    CHECK(lt7911exs_firmware_sync("test", &reset) != ESP_OK);
    CHECK(reset && !model_slot_holds_image());
    CHECK(!model_slot_has_image_crc());

    model_bad_flash_byte(0x1234, 0);
    CHECK(lt7911exs_firmware_sync("test", &reset) == ESP_OK);
    CHECK(reset && model_slot_holds_image());
}

static void host_access_left_open_resets_the_bridge(void)
{
    model_power_on(SLOT_IMAGE, false);
    lt7911exs_attach(&ctx);
    model_fail_writes(LT_E0_HOST_ACCESS, 0, 1);
    const esp_err_t probe = lt7911exs_probe_chip(&ctx);
    CHECK(model_host_access_opens == 1);
    CHECK(!model_host_access() && model_firmware_runs());
    CHECK(probe != ESP_OK);
    CHECK(model_slot_holds_image());
    CHECK(lt7911exs_probe_chip(&ctx) == ESP_OK && lt7911exs_has_interface());
}

static const struct {
    const char *name;
    void (*run)(void);
} all[] = {
#define SCENARIO(name) { #name, name }
    SCENARIO(failed_offer_is_reported),
    SCENARIO(status_not_read_at_the_start_still_gets_the_offer),
    SCENARIO(withdrawal_taken_without_an_answer_is_followed_by_the_offer),
    SCENARIO(output_that_stays_on_fails_the_stop),
    SCENARIO(stop_without_an_answer_is_no_error),
    SCENARIO(failed_edid_at_setup_is_reported),
    SCENARIO(offer_left_over_is_made_with_the_same_edid),
    SCENARIO(withdrawal_left_over_is_made_with_the_same_edid),
    SCENARIO(edid_taken_without_an_answer_still_gets_the_withdrawal),
    SCENARIO(edid_command_that_does_not_start_owes_no_withdrawal),
    SCENARIO(edid_command_cut_before_its_sequence_number_owes_no_withdrawal),
    SCENARIO(withdrawal_by_the_caller_settles_the_one_left_over),
    SCENARIO(edid_already_offered_leaves_the_source_alone),
    SCENARIO(restore_after_firmware_restart_is_retried),
    SCENARIO(restore_keeps_a_hidden_input_withdrawn),
    SCENARIO(show_after_an_unseen_restart_carries_the_edid),
    SCENARIO(restart_is_served_by_the_setup_check_alone),
    SCENARIO(offer_before_the_restore_carries_the_edid),
    SCENARIO(interrupt_line_held_low_does_not_spin),
    SCENARIO(causes_that_stay_do_not_spin),
    SCENARIO(event_ends_the_wait),
    SCENARIO(blank_slot_is_programmed),
    SCENARIO(slot_that_reads_back_wrong_is_programmed_again),
    SCENARIO(failed_firmware_write_fails_the_probe),
    SCENARIO(programming_that_does_not_start_keeps_the_slot),
    SCENARIO(erase_after_the_last_failure_is_tried_again),
    SCENARIO(slot_that_kept_its_crc_after_a_failure_is_programmed_at_the_next_start),
    SCENARIO(slot_that_failed_is_programmed_at_the_next_start),
    SCENARIO(host_access_left_open_resets_the_bridge),
};

int main(int argc, char **argv)
{
    if (argc < 2) {
        for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i) {
            puts(all[i].name);
        }
        return 0;
    }
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i) {
        if (strcmp(argv[1], all[i].name) == 0) {
            all[i].run();
            return 0;
        }
    }
    return 2;
}
'''

variants = {
    "hdmi": "CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_HDMI",
    "typec": "CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_TYPEC",
}
inputs = "\n".join(f"#define {option} 0" for option in variants.values())

failed = []
for variant, option in variants.items():
    with tempfile.TemporaryDirectory(prefix=f"video-lt7911exs-{variant}-") as directory:
        path = Path(directory)
        for name, text in headers.items():
            (path / name).parent.mkdir(parents=True, exist_ok=True)
            (path / name).write_text(text)
        (path / "sdkconfig.h").write_text(
            "#pragma once\n" + inputs.replace(f"{option} 0", f"{option} 1") +
            "\n#define CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INT 1\n"
            "#define CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_EMBED_FIRMWARE 1\n")
        (path / "model.c").write_text(model)
        (path / "scenarios.c").write_text(scenarios)
        image = bridge / f"firmware/lt7911exs_{variant}.bin"
        subprocess.run([
            "cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1",
            f'-DIMAGE_SYMBOL="_binary_lt7911exs_{variant}_bin"', f'-DIMAGE_PATH="{image}"',
            "-I", str(path), "-I", str(bridge), "-I", str(bridge / "include"),
            "-I", str(components / "jetkvm_settings/include"),
            str(path / "model.c"), str(path / "scenarios.c"),
            str(bridge / "lt7911exs.c"), str(bridge / f"lt7911exs_{variant}.c"),
            str(bridge / "lt7911exs_flash.c"),
            "-o", str(path / "test"),
        ], check=True)
        names = subprocess.run([str(path / "test")], check=True, capture_output=True,
                               text=True).stdout.split()
        for name in names:
            result = subprocess.run([str(path / "test"), name], capture_output=True, text=True)
            if result.returncode != 0:
                failed.append(f"{variant} {name}: {result.stderr.strip() or result.returncode}")
        print(f"LT7911EXS {variant}: {len(names)} scenarios against the bridge model")

if failed:
    raise SystemExit("FAIL\n" + "\n".join(failed))
print("LT7911EXS bridge model: PASS")
