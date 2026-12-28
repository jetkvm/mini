/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include "jetkvm_cloud_config.h"

#include <stddef.h>
#include <string.h>

#include "jetkvm_memory_policy.h"
#include "nvs.h"

#define CLOUD_NVS_NAMESPACE "jkvm_cloud"
#define CLOUD_NVS_CONFIG_KEY "config"
#define CLOUD_NVS_RECORD_MAGIC 0x46434b4aU /* "JKCF" in little endian */
#define CLOUD_NVS_RECORD_V2_VERSION 2U

/* A registration without an OIDC issuer (Google) keeps this version 1 record,
 * so firmware from before the issuer field still reads it. */
typedef struct {
    uint32_t magic;
    uint32_t schema_version;
    char cloud_url[JETKVM_CLOUD_URL_CAPACITY];
    char cloud_app_url[JETKVM_CLOUD_APP_URL_CAPACITY];
    char cloud_token[JETKVM_CLOUD_TOKEN_CAPACITY];
    char google_identity[JETKVM_CLOUD_IDENTITY_CAPACITY];
    uint32_t crc32;
} cloud_nvs_record_v1_t;

typedef struct {
    uint32_t magic;
    uint32_t schema_version;
    char cloud_url[JETKVM_CLOUD_URL_CAPACITY];
    char cloud_app_url[JETKVM_CLOUD_APP_URL_CAPACITY];
    char cloud_token[JETKVM_CLOUD_TOKEN_CAPACITY];
    char google_identity[JETKVM_CLOUD_IDENTITY_CAPACITY];
    char oidc_issuer[JETKVM_CLOUD_OIDC_ISSUER_CAPACITY];
    uint32_t crc32;
} cloud_nvs_record_v2_t;

typedef union {
    cloud_nvs_record_v1_t v1;
    cloud_nvs_record_v2_t v2;
} cloud_nvs_record_t;

_Static_assert(offsetof(cloud_nvs_record_v1_t, crc32) + sizeof(uint32_t) ==
                   sizeof(cloud_nvs_record_v1_t),
               "cloud record CRC must be the final field");
_Static_assert(offsetof(cloud_nvs_record_v2_t, crc32) +
                       sizeof(uint32_t) ==
                   sizeof(cloud_nvs_record_v2_t),
               "cloud record CRC must be the final field");
_Static_assert(sizeof(cloud_nvs_record_v1_t) !=
                   sizeof(cloud_nvs_record_v2_t),
               "the record size tells the two versions apart");

static uint32_t record_crc32(const void *data, size_t size)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8U; ++bit) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1U) ^ (0xedb88320U & mask);
        }
    }
    return ~crc;
}

static void secure_zero(void *value, size_t size)
{
    volatile unsigned char *bytes = value;
    while (size-- > 0U) {
        *bytes++ = 0U;
    }
}

static cloud_nvs_record_t *record_alloc(void)
{
    cloud_nvs_record_t *record =
        jetkvm_memory_policy_control_alloc(sizeof(*record));
    if (record) {
        memset(record, 0, sizeof(*record));
    }
    return record;
}

static void record_free(cloud_nvs_record_t *record)
{
    if (record) {
        secure_zero(record, sizeof(*record));
        jetkvm_memory_policy_control_free(record);
    }
}

#define COPY_FIELD(destination, source, field) \
    memcpy((destination)->field, (source)->field, sizeof((destination)->field))
#define COPY_REGISTRATION_FIELDS(destination, source)       \
    do {                                                    \
        COPY_FIELD(destination, source, cloud_url);         \
        COPY_FIELD(destination, source, cloud_app_url);     \
        COPY_FIELD(destination, source, cloud_token);       \
        COPY_FIELD(destination, source, google_identity);   \
    } while (0)

static esp_err_t record_to_config(const cloud_nvs_record_t *record,
                                  size_t record_size,
                                  jetkvm_cloud_config_t *config)
{
    bool has_issuer = record_size == sizeof(record->v2);
    uint32_t expected_version = has_issuer
                                    ? CLOUD_NVS_RECORD_V2_VERSION
                                    : JETKVM_CLOUD_CONFIG_SCHEMA_VERSION;
    if (record->v1.magic != CLOUD_NVS_RECORD_MAGIC ||
        record->v1.schema_version != expected_version) {
        return ESP_ERR_INVALID_VERSION;
    }
    uint32_t stored_crc = has_issuer ? record->v2.crc32
                                     : record->v1.crc32;
    size_t crc_offset = has_issuer
                            ? offsetof(cloud_nvs_record_v2_t, crc32)
                            : offsetof(cloud_nvs_record_v1_t, crc32);
    if (stored_crc != record_crc32(record, crc_offset)) {
        return ESP_ERR_INVALID_CRC;
    }
    memset(config, 0, sizeof(*config));
    config->schema_version = JETKVM_CLOUD_CONFIG_SCHEMA_VERSION;
    if (has_issuer) {
        COPY_REGISTRATION_FIELDS(config, &record->v2);
        COPY_FIELD(config, &record->v2, oidc_issuer);
    } else {
        COPY_REGISTRATION_FIELDS(config, &record->v1);
    }
    return ESP_OK;
}

static size_t config_to_record(const jetkvm_cloud_config_t *config,
                               cloud_nvs_record_t *record)
{
    memset(record, 0, sizeof(*record));
    record->v1.magic = CLOUD_NVS_RECORD_MAGIC;
    if (config->oidc_issuer[0] == '\0') {
        record->v1.schema_version = JETKVM_CLOUD_CONFIG_SCHEMA_VERSION;
        COPY_REGISTRATION_FIELDS(&record->v1, config);
        record->v1.crc32 = record_crc32(
            record, offsetof(cloud_nvs_record_v1_t, crc32));
        return sizeof(record->v1);
    }
    record->v2.schema_version = CLOUD_NVS_RECORD_V2_VERSION;
    COPY_REGISTRATION_FIELDS(&record->v2, config);
    COPY_FIELD(&record->v2, config, oidc_issuer);
    record->v2.crc32 = record_crc32(
        record, offsetof(cloud_nvs_record_v2_t, crc32));
    return sizeof(record->v2);
}

esp_err_t jetkvm_cloud_config_load(jetkvm_cloud_config_t *config)
{
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }
    jetkvm_cloud_config_defaults(config);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(CLOUD_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }

    size_t record_size = 0U;
    err = nvs_get_blob(handle, CLOUD_NVS_CONFIG_KEY, NULL, &record_size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        nvs_close(handle);
        return err;
    }
    if (record_size != sizeof(cloud_nvs_record_v1_t) &&
        record_size != sizeof(cloud_nvs_record_v2_t)) {
        nvs_close(handle);
        return ESP_ERR_INVALID_SIZE;
    }

    cloud_nvs_record_t *record = record_alloc();
    if (!record) {
        nvs_close(handle);
        return ESP_ERR_NO_MEM;
    }
    err = nvs_get_blob(handle, CLOUD_NVS_CONFIG_KEY, record, &record_size);
    nvs_close(handle);
    if (err != ESP_OK) {
        record_free(record);
        return err;
    }
    err = record_to_config(record, record_size, config);
    record_free(record);
    if (err != ESP_OK) {
        return err;
    }
    return jetkvm_cloud_config_validate(config) ? ESP_OK :
                                                  ESP_ERR_INVALID_STATE;
}

esp_err_t jetkvm_cloud_config_save(const jetkvm_cloud_config_t *config)
{
    if (!jetkvm_cloud_config_validate(config)) {
        return ESP_ERR_INVALID_ARG;
    }
    cloud_nvs_record_t *record = record_alloc();
    if (!record) {
        return ESP_ERR_NO_MEM;
    }
    size_t record_size = config_to_record(config, record);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(CLOUD_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        record_free(record);
        return err;
    }
    err = nvs_set_blob(handle, CLOUD_NVS_CONFIG_KEY, record, record_size);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    record_free(record);
    return err;
}

esp_err_t jetkvm_cloud_config_clear_registration_persisted(void)
{
    jetkvm_cloud_config_t *config =
        jetkvm_memory_policy_control_alloc(sizeof(*config));
    if (!config) {
        return ESP_ERR_NO_MEM;
    }
    memset(config, 0, sizeof(*config));
    esp_err_t err = jetkvm_cloud_config_load(config);
    if (err != ESP_OK) {
        secure_zero(config, sizeof(*config));
        jetkvm_memory_policy_control_free(config);
        return err;
    }
    jetkvm_cloud_config_clear_registration(config);
    err = jetkvm_cloud_config_save(config);
    secure_zero(config, sizeof(*config));
    jetkvm_memory_policy_control_free(config);
    return err;
}
