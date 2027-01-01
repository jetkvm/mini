#include "video_jpeg.h"

#include <stdatomic.h>

#include "esp_cache.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "video_screenshot_geometry.h"

#define JPEG_TIMEOUT_MS 500

static const char *TAG = "video_jpeg";

esp_err_t video_jpeg_engine(jpeg_encoder_handle_t *engine)
{
    static atomic_flag creating = ATOMIC_FLAG_INIT;
    static jpeg_encoder_handle_t shared;
    while (atomic_flag_test_and_set(&creating)) {
        vTaskDelay(1);
    }
    esp_err_t error = ESP_OK;
    if (shared == NULL) {
        const jpeg_encode_engine_cfg_t config = {.timeout_ms = JPEG_TIMEOUT_MS};
        error = jpeg_new_encoder_engine(&config, &shared);
        if (error != ESP_OK) {
            shared = NULL;
            ESP_LOGE(TAG, "JPEG encoder unavailable: %s", esp_err_to_name(error));
        }
    }
    *engine = shared;
    atomic_flag_clear(&creating);
    return error;
}

esp_err_t video_jpeg_encode_capture(const uint8_t *pixels, size_t registered_bytes,
                                    uint16_t width, uint16_t height,
                                    uint8_t quality, uint8_t *output,
                                    size_t capacity, size_t *size)
{
    if (width % VIDEO_JPEG_WIDTH_ALIGN != 0U || height % 2U != 0U) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    jpeg_encoder_handle_t engine;
    esp_err_t error = video_jpeg_engine(&engine);
    if (error != ESP_OK) {
        return error;
    }
    const jpeg_encode_cfg_t config = {
        .width = width,
        .height = video_screenshot_align_mcu(height),
        .src_type = JPEG_ENCODE_IN_FORMAT_YUV420,
        .sub_sample = JPEG_DOWN_SAMPLING_YUV420,
        .image_quality = quality,
    };
    uint32_t encoded = 0;
    error = jpeg_encoder_process(engine, &config, pixels, (uint32_t)registered_bytes,
                                 output, (uint32_t)capacity, &encoded);
    if (error != ESP_OK) {
        return error;
    }
    const size_t header = video_screenshot_jpeg_set_size(output, encoded, width, height);
    if (header == 0U) {
        return ESP_FAIL;
    }
    /* Clean the header: the buffer's next owner is a DMA engine. */
    (void)esp_cache_msync(output, header, ESP_CACHE_MSYNC_FLAG_DIR_C2M |
                                          ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    *size = encoded;
    return ESP_OK;
}
