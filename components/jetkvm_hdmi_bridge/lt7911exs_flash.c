/* LT7911EXS firmware update over I2C.
 *
 * The bridge runs its firmware from an SPI flash that the host reaches
 * through the bridge's flash controller in bank E0. The image built into
 * this firmware (firmware/lt7911exs_<variant>.bin) is the one the driver was
 * verified with; at start the driver compares the CRC stored at the end of
 * the bridge's firmware slot with the CRC of that image and programs the
 * slot when they differ, as jetkvm_c5_wifi does for the ESP32-C5. */

#include "sdkconfig.h"

#if CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_EMBED_FIRMWARE

#include "lt7911exs_internal.h"
#include "lt7911exs_regs.h"

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "nvs.h"

/* Firmware slot 0: 64 KiB at flash address 0, the image padded with 0xFF
 * and its CRC in the last four bytes. */
#define SLOT_SIZE        0x10000U
#define SLOT_CRC_OFFSET  (SLOT_SIZE - 4U)
/* The sector that the vendor's programmer erases before it writes a slot. */
#define VALIDITY_SECTOR  0x7f000U
/* The flash controller's FIFO takes 32 bytes per transfer. */
#define FLASH_CHUNK      32U
#define PROGRAM_ATTEMPTS 3

/* Bank E0 flash controller. */
#define FC_TRIGGER       0x51 /* 1 then 0 runs the loaded command */
#define FC_COMMAND       0x54
#define FC_OPCODE        0x55
#define FC_READ_LENGTH   0x56 /* 3 bytes, little endian */
#define FC_ADDRESS       0x5a /* 3 bytes, big endian */
#define FC_WRITE_FIFO    0x5d
#define FC_READ_FIFO     0x5e
#define FC_PROGRAM       0x5f
#define FC_BUS_SELECT    0x7b

#if CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_TYPEC
extern const uint8_t image_start[] asm("_binary_lt7911exs_typec_bin_start");
extern const uint8_t image_end[] asm("_binary_lt7911exs_typec_bin_end");
#elif CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_HDMI
extern const uint8_t image_start[] asm("_binary_lt7911exs_hdmi_bin_start");
extern const uint8_t image_end[] asm("_binary_lt7911exs_hdmi_bin_end");
#else
#error "no LT7911EXS firmware image for the selected input"
#endif

static esp_err_t wb(uint8_t reg, uint8_t value)
{
    const uint8_t buffer[2] = { reg, value };
    return lt7911exs_raw_write(buffer, sizeof(buffer));
}

static esp_err_t wseq(const uint8_t *pairs, size_t count)
{
    for (size_t i = 0; i < count; i += 2) {
        esp_err_t err = wb(pairs[i], pairs[i + 1]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
#define WSEQ(...) wseq((const uint8_t[]){ __VA_ARGS__ }, sizeof((const uint8_t[]){ __VA_ARGS__ }))

static esp_err_t host_access(void)
{
    return WSEQ(LT_REG_BANK, LT_BANK_STATUS, LT_E0_HOST_ACCESS, 1);
}

static esp_err_t set_address(uint32_t address)
{
    return WSEQ(FC_ADDRESS, (uint8_t)(address >> 16), FC_ADDRESS + 1, (uint8_t)(address >> 8),
                FC_ADDRESS + 2, (uint8_t)address);
}

static esp_err_t write_enable(void)
{
    return WSEQ(FC_COMMAND, 0x01, FC_OPCODE, 0x06, FC_TRIGGER, 1, FC_TRIGGER, 0);
}

static esp_err_t erase(uint32_t address, uint8_t opcode, uint32_t wait_ms)
{
    ESP_RETURN_ON_ERROR(host_access(), "lt7911exs", "host access");
    ESP_RETURN_ON_ERROR(write_enable(), "lt7911exs", "write enable");
    ESP_RETURN_ON_ERROR(WSEQ(FC_COMMAND, 0x05, FC_OPCODE, opcode), "lt7911exs", "erase command");
    ESP_RETURN_ON_ERROR(set_address(address), "lt7911exs", "erase address");
    ESP_RETURN_ON_ERROR(WSEQ(FC_TRIGGER, 1, FC_TRIGGER, 0), "lt7911exs", "erase start");
    vTaskDelay(pdMS_TO_TICKS(wait_ms));
    return ESP_OK;
}

static esp_err_t read_flash_begin(void)
{
    ESP_RETURN_ON_ERROR(host_access(), "lt7911exs", "host access");
    ESP_RETURN_ON_ERROR(WSEQ(FC_PROGRAM, 0x08, FC_PROGRAM, 0x00), "lt7911exs", "fifo reset");
    vTaskDelay(pdMS_TO_TICKS(100));
    return host_access();
}

static esp_err_t read_flash(uint32_t address, uint8_t *data, size_t len)
{
    while (len != 0) {
        const size_t chunk = len < FLASH_CHUNK ? len : FLASH_CHUNK;
        ESP_RETURN_ON_ERROR(WSEQ(FC_COMMAND, 0x45, FC_OPCODE, 0x03, FC_READ_LENGTH, (uint8_t)chunk,
                                 FC_READ_LENGTH + 1, 0, FC_READ_LENGTH + 2, 0),
                            "lt7911exs", "read command");
        ESP_RETURN_ON_ERROR(set_address(address), "lt7911exs", "read address");
        ESP_RETURN_ON_ERROR(wb(FC_TRIGGER, 1), "lt7911exs", "read start");
        ESP_RETURN_ON_ERROR(lt7911exs_raw_read(FC_READ_FIFO, data, chunk), "lt7911exs", "read fifo");
        ESP_RETURN_ON_ERROR(wb(FC_TRIGGER, 0), "lt7911exs", "read end");
        address += chunk;
        data += chunk;
        len -= chunk;
    }
    return ESP_OK;
}

/* Byte offset -> slot content: the image, then 0xFF up to the CRC. */
static uint8_t slot_byte(size_t offset, size_t image_size)
{
    return offset < image_size ? image_start[offset] : 0xff;
}

/* The CRC the bridge's boot code checks: CRC-32 with polynomial 0x04C11DB7,
 * initial value 0xFFFFFFFF, no reflection, over little-endian words. */
static uint32_t slot_crc(size_t image_size)
{
    uint32_t crc = 0xffffffffU;
    for (size_t offset = 0; offset < SLOT_CRC_OFFSET; offset += 4) {
        crc ^= (uint32_t)slot_byte(offset, image_size) |
               (uint32_t)slot_byte(offset + 1, image_size) << 8 |
               (uint32_t)slot_byte(offset + 2, image_size) << 16 |
               (uint32_t)slot_byte(offset + 3, image_size) << 24;
        for (int bit = 0; bit < 32; ++bit) {
            crc = (crc & 0x80000000U) ? (crc << 1) ^ 0x04c11db7U : crc << 1;
        }
    }
    return crc;
}

static esp_err_t fifo_write(const uint8_t *data, size_t len)
{
    uint8_t buffer[1 + FLASH_CHUNK];
    buffer[0] = FC_WRITE_FIFO;
    memcpy(&buffer[1], data, len);
    return lt7911exs_raw_write(buffer, 1 + len);
}

static esp_err_t program(size_t image_size, uint32_t crc, bool *crc_stored)
{
    /* The 64 KiB block of the slot, then the validity sector. */
    ESP_RETURN_ON_ERROR(erase(0, 0xd8, 2000), "lt7911exs", "slot erase");
    ESP_RETURN_ON_ERROR(WSEQ(LT_REG_BANK, LT_BANK_STATUS, FC_TRIGGER, 0, FC_BUS_SELECT, 0x50),
                        "lt7911exs", "validity select");
    ESP_RETURN_ON_ERROR(erase(VALIDITY_SECTOR, 0x20, 300), "lt7911exs", "validity erase");
    ESP_RETURN_ON_ERROR(WSEQ(LT_REG_BANK, LT_BANK_STATUS, FC_TRIGGER, 0, FC_BUS_SELECT, 0x40),
                        "lt7911exs", "slot select");

    ESP_RETURN_ON_ERROR(host_access(), "lt7911exs", "host access");
    ESP_RETURN_ON_ERROR(wb(FC_PROGRAM, 0x01), "lt7911exs", "program on");
    ESP_RETURN_ON_ERROR(set_address(0), "lt7911exs", "program address");
    for (size_t offset = 0; offset < image_size; offset += FLASH_CHUNK) {
        uint8_t chunk[FLASH_CHUNK];
        for (size_t i = 0; i < FLASH_CHUNK; ++i) {
            chunk[i] = slot_byte(offset + i, image_size);
        }
        ESP_RETURN_ON_ERROR(fifo_write(chunk, sizeof(chunk)), "lt7911exs", "program data");
        esp_rom_delay_us(2000);
    }
    ESP_RETURN_ON_ERROR(wb(FC_PROGRAM, 0x00), "lt7911exs", "program off");

    /* The CRC goes through the short-write path of the page programmer. */
    const uint8_t tail[4] = { (uint8_t)crc, (uint8_t)(crc >> 8), (uint8_t)(crc >> 16),
                              (uint8_t)(crc >> 24) };
    ESP_RETURN_ON_ERROR(host_access(), "lt7911exs", "host access");
    ESP_RETURN_ON_ERROR(wb(FC_PROGRAM, 0x01), "lt7911exs", "tail on");
    ESP_RETURN_ON_ERROR(set_address(SLOT_CRC_OFFSET), "lt7911exs", "tail address");
    *crc_stored = true;
    ESP_RETURN_ON_ERROR(fifo_write(tail, sizeof(tail)), "lt7911exs", "tail data");
    ESP_RETURN_ON_ERROR(WSEQ(FC_PROGRAM, 0x05, FC_PROGRAM, 0x01), "lt7911exs", "tail commit");
    esp_rom_delay_us(1000);
    return wb(FC_PROGRAM, 0x00);
}

static esp_err_t verify(size_t image_size, uint32_t crc)
{
    uint8_t data[FLASH_CHUNK];
    ESP_RETURN_ON_ERROR(read_flash_begin(), "lt7911exs", "verify begin");
    for (size_t offset = 0; offset < SLOT_SIZE; offset += sizeof(data)) {
        ESP_RETURN_ON_ERROR(read_flash(offset, data, sizeof(data)), "lt7911exs", "verify read");
        for (size_t i = 0; i < sizeof(data); ++i) {
            const size_t at = offset + i;
            const uint8_t want = at < SLOT_CRC_OFFSET ? slot_byte(at, image_size)
                                                       : (uint8_t)(crc >> (8U * (at - SLOT_CRC_OFFSET)));
            if (data[i] != want) {
                ESP_LOGE("lt7911exs", "firmware verify: 0x%02x at 0x%05x, expected 0x%02x",
                         data[i], (unsigned)at, want);
                return ESP_ERR_INVALID_CRC;
            }
        }
    }
    return ESP_OK;
}

/* Kept in the Mini from the start of a programming until the slot read
 * back as written. The CRC is in the slot before that, and the erase that
 * takes it out after a failure can fail as well. */
#define SLOT_NVS_NAMESPACE "jk_bridge"
#define SLOT_NVS_UNVERIFIED "fw_unverified"

static bool slot_unverified(void)
{
    nvs_handle_t handle;
    uint8_t unverified = 0;
    if (nvs_open(SLOT_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    (void)nvs_get_u8(handle, SLOT_NVS_UNVERIFIED, &unverified);
    nvs_close(handle);
    return unverified != 0;
}

static esp_err_t slot_set_unverified(bool unverified)
{
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(SLOT_NVS_NAMESPACE, NVS_READWRITE, &handle), "lt7911exs",
                        "slot state open");
    esp_err_t err = unverified ? nvs_set_u8(handle, SLOT_NVS_UNVERIFIED, 1)
                               : nvs_erase_key(handle, SLOT_NVS_UNVERIFIED);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static esp_err_t sync_locked(const char *log_tag, bool *opened, bool *written)
{
    const size_t image_size = (size_t)(image_end - image_start);
    ESP_RETURN_ON_FALSE(image_size != 0 && image_size <= SLOT_CRC_OFFSET, ESP_ERR_INVALID_SIZE,
                        log_tag, "built-in bridge firmware has a bad size");
    const uint32_t crc = slot_crc(image_size);
    uint8_t stored[4] = { 0 };
    /* A running firmware of ours publishes the CRC of its slot. Reading the
     * flash instead opens the other banks to the host, which stops the
     * firmware meanwhile; a source that gets no answer from it in that time
     * can give up on the port. */
    uint8_t magic = 0;
    const bool unverified = slot_unverified();
    if (unverified) {
        ESP_LOGW(log_tag, "bridge firmware slot was written and not verified");
    }
    if (!unverified && wb(LT_REG_BANK, LT_BANK_STATUS) == ESP_OK &&
        lt7911exs_raw_read(LT_E0_IF_ID, &magic, 1) == ESP_OK &&
        (magic & LT_IF_ID_MASK) == LT_IF_ID &&
        lt7911exs_raw_read(LT_E0_SLOT_CRC, stored, sizeof(stored)) == ESP_OK &&
        ((uint32_t)stored[0] | (uint32_t)stored[1] << 8 | (uint32_t)stored[2] << 16 |
         (uint32_t)stored[3] << 24) == crc) {
        ESP_LOGI(log_tag, "bridge firmware up to date (crc 0x%08" PRIx32 ")", crc);
        return ESP_OK;
    }
    *opened = true;
    ESP_RETURN_ON_ERROR(read_flash_begin(), log_tag, "bridge firmware read failed");
    ESP_RETURN_ON_ERROR(read_flash(SLOT_CRC_OFFSET, stored, sizeof(stored)), log_tag,
                        "bridge firmware CRC read failed");
    const uint32_t found = (uint32_t)stored[0] | (uint32_t)stored[1] << 8 |
                           (uint32_t)stored[2] << 16 | (uint32_t)stored[3] << 24;
    if (found == crc && !unverified) {
        ESP_LOGI(log_tag, "bridge firmware up to date (crc 0x%08" PRIx32 ")", crc);
        return ESP_OK;
    }
    ESP_LOGW(log_tag, "bridge firmware crc 0x%08" PRIx32 ", built-in image 0x%08" PRIx32
             " (%u bytes): programming", found, crc, (unsigned)image_size);
    *written = true;
    esp_err_t err = slot_set_unverified(true);
    if (err != ESP_OK) {
        ESP_LOGE(log_tag, "bridge firmware slot state not stored: %s", esp_err_to_name(err));
    }
    bool crc_stored = false;
    for (int attempt = 1; attempt <= PROGRAM_ATTEMPTS; ++attempt) {
        err = program(image_size, crc, &crc_stored);
        if (err != ESP_OK) {
            ESP_LOGE(log_tag, "bridge firmware programming failed: %s", esp_err_to_name(err));
            break;
        }
        err = verify(image_size, crc);
        if (err == ESP_OK) {
            ESP_LOGI(log_tag, "bridge firmware programmed and verified");
            if (slot_set_unverified(false) != ESP_OK) {
                ESP_LOGE(log_tag, "bridge firmware slot state not cleared");
            }
            return ESP_OK;
        }
        ESP_LOGE(log_tag, "bridge firmware verify %d of %d failed: %s", attempt,
                 PROGRAM_ATTEMPTS, esp_err_to_name(err));
    }
    /* program() stores the CRC before the slot is read back. A slot that
     * did not verify must not keep it: the next start would take the slot
     * as up to date. A slot that program() did not get to keeps what it
     * has. */
    if (crc_stored) {
        esp_err_t erased = ESP_FAIL;
        for (int attempt = 0; attempt < PROGRAM_ATTEMPTS && erased != ESP_OK; ++attempt) {
            erased = erase(0, 0xd8, 2000);
        }
        if (erased != ESP_OK) {
            ESP_LOGE(log_tag, "bridge firmware slot not erased after the failure");
        }
    }
    return err;
}

esp_err_t lt7911exs_firmware_sync(const char *log_tag, bool *reset)
{
    bool opened = false;
    *reset = false;
    esp_err_t err = sync_locked(log_tag, &opened, reset);
    /* Leave the flash controller idle and the other banks closed again. */
    const esp_err_t closed = WSEQ(LT_REG_BANK, LT_BANK_STATUS, LT_E0_HOST_ACCESS, 0);
    if (opened && closed != ESP_OK) {
        ESP_LOGE(log_tag, "bridge host access not closed: %s", esp_err_to_name(closed));
        *reset = true;
        if (err == ESP_OK) {
            err = closed;
        }
    }
    return err;
}

#endif
