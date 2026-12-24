#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "jetkvm_cloud_config.h"
#include "mock_nvs.h"

#define RECORD_SIZE_BEFORE_THE_ISSUER 2448U
#define TEST_ISSUER "https://auth.example.test/application/o/jetkvm/"

/* The record as firmware from before the OIDC issuer writes it. */
typedef struct {
    uint32_t magic;
    uint32_t schema_version;
    char cloud_url[513];
    char cloud_app_url[513];
    char cloud_token[1025];
    char google_identity[384];
    uint32_t crc32;
} record_before_the_issuer_t;

static uint32_t crc32_of(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8U; ++bit) {
            crc = (crc >> 1U) ^ (0xedb88320U & (uint32_t)-(int32_t)(crc & 1U));
        }
    }
    return ~crc;
}

static void configure_registered(jetkvm_cloud_config_t *config,
                                 const char *api_url)
{
    jetkvm_cloud_config_defaults(config);
    assert(jetkvm_cloud_config_set_urls(
               config, api_url, "https://app.example.test") == ESP_OK);
    assert(jetkvm_cloud_config_set_registration(
               config, "opaque-permanent-token",
               "client.apps.googleusercontent.com:subject", "") == ESP_OK);
}

static void test_record_saved_before_the_issuer_loads_as_google(void)
{
    record_before_the_issuer_t old = { .magic = 0x46434b4aU,
                                       .schema_version = 1U };
    strcpy(old.cloud_url, "https://api.example.test");
    strcpy(old.cloud_app_url, "https://app.example.test");
    strcpy(old.cloud_token, "opaque-permanent-token");
    strcpy(old.google_identity, "client.apps.googleusercontent.com:subject");
    old.crc32 = crc32_of(&old, offsetof(record_before_the_issuer_t, crc32));
    assert(sizeof(old) == RECORD_SIZE_BEFORE_THE_ISSUER);

    mock_nvs_reset();
    mock_nvs_set_committed(&old, sizeof(old));
    jetkvm_cloud_config_t loaded;
    assert(jetkvm_cloud_config_load(&loaded) == ESP_OK);
    assert(jetkvm_cloud_config_is_registered(&loaded));
    assert(strcmp(loaded.google_identity, old.google_identity) == 0);
    assert(loaded.oidc_issuer[0] == '\0');

    assert(jetkvm_cloud_config_save(&loaded) == ESP_OK);
    assert(mock_nvs_committed_size() == sizeof(old));
    assert(memcmp(mock_nvs_committed(), &old, sizeof(old)) == 0);
}

static void test_issuer_survives_a_restart_and_deregistration(void)
{
    mock_nvs_reset();
    jetkvm_cloud_config_t config;
    jetkvm_cloud_config_defaults(&config);
    assert(jetkvm_cloud_config_set_registration(
               &config, "opaque-permanent-token", "cloud-client:user-1",
               TEST_ISSUER) == ESP_OK);
    assert(jetkvm_cloud_config_save(&config) == ESP_OK);
    size_t record_size = mock_nvs_committed_size();
    assert(record_size > RECORD_SIZE_BEFORE_THE_ISSUER);

    jetkvm_cloud_config_t loaded;
    memset(&loaded, 0xa5, sizeof(loaded));
    assert(jetkvm_cloud_config_load(&loaded) == ESP_OK);
    assert(memcmp(&loaded, &config, sizeof(config)) == 0);
    assert(strcmp(loaded.oidc_issuer, TEST_ISSUER) == 0);

    mock_nvs_corrupt_byte(record_size - 1U, 0x01U);
    assert(jetkvm_cloud_config_load(&loaded) == ESP_ERR_INVALID_CRC);
    mock_nvs_corrupt_byte(record_size - 1U, 0x01U);
    mock_nvs_corrupt_byte(sizeof(uint32_t), 0x03U);
    assert(jetkvm_cloud_config_load(&loaded) == ESP_ERR_INVALID_VERSION);
    mock_nvs_corrupt_byte(sizeof(uint32_t), 0x03U);

    assert(jetkvm_cloud_config_clear_registration_persisted() == ESP_OK);
    assert(mock_nvs_committed_size() == RECORD_SIZE_BEFORE_THE_ISSUER);
    assert(jetkvm_cloud_config_load(&loaded) == ESP_OK);
    assert(!jetkvm_cloud_config_is_registered(&loaded));
    assert(loaded.oidc_issuer[0] == '\0');
}

int main(void)
{
    mock_nvs_reset();
    jetkvm_cloud_config_t config;
    assert(jetkvm_cloud_config_load(&config) == ESP_OK);
    assert(strcmp(config.cloud_url, JETKVM_DEFAULT_CLOUD_URL) == 0);
    assert(!jetkvm_cloud_config_is_registered(&config));

    configure_registered(&config, "https://first.example.test");
    assert(jetkvm_cloud_config_save(&config) == ESP_OK);
    assert(mock_nvs_committed_size() == RECORD_SIZE_BEFORE_THE_ISSUER);

    jetkvm_cloud_config_t loaded;
    memset(&loaded, 0xa5, sizeof(loaded));
    assert(jetkvm_cloud_config_load(&loaded) == ESP_OK);
    assert(memcmp(&loaded, &config, sizeof(config)) == 0);
    assert(jetkvm_cloud_config_is_registered(&loaded));

    jetkvm_cloud_config_t second;
    configure_registered(&second, "https://second.example.test");
    mock_nvs_fail_next_commit();
    assert(jetkvm_cloud_config_save(&second) == ESP_FAIL);
    assert(jetkvm_cloud_config_load(&loaded) == ESP_OK);
    assert(strcmp(loaded.cloud_url, "https://first.example.test") == 0);

    size_t record_size = mock_nvs_committed_size();
    mock_nvs_corrupt_byte(record_size - 1U, 0x01U);
    assert(jetkvm_cloud_config_load(&loaded) == ESP_ERR_INVALID_CRC);

    mock_nvs_reset();
    assert(jetkvm_cloud_config_save(&config) == ESP_OK);
    mock_nvs_corrupt_byte(sizeof(uint32_t), 0x01U);
    assert(jetkvm_cloud_config_load(&loaded) == ESP_ERR_INVALID_VERSION);

    mock_nvs_reset();
    assert(jetkvm_cloud_config_save(&config) == ESP_OK);
    assert(jetkvm_cloud_config_clear_registration_persisted() == ESP_OK);
    assert(jetkvm_cloud_config_load(&loaded) == ESP_OK);
    assert(!jetkvm_cloud_config_is_registered(&loaded));
    assert(strcmp(loaded.cloud_url, "https://first.example.test") == 0);

    test_record_saved_before_the_issuer_loads_as_google();
    test_issuer_survives_a_restart_and_deregistration();
    puts("JetKVM cloud NVS transactional record: OK");
    return 0;
}
