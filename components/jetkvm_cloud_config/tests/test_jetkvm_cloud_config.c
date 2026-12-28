#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "jetkvm_cloud_config.h"

static void test_defaults_and_registration(void)
{
    jetkvm_cloud_config_t config;
    jetkvm_cloud_config_defaults(&config);
    assert(jetkvm_cloud_config_validate(&config));
    assert(!jetkvm_cloud_config_is_registered(&config));
    assert(strcmp(config.cloud_url, JETKVM_DEFAULT_CLOUD_URL) == 0);
    assert(strcmp(config.cloud_app_url, JETKVM_DEFAULT_CLOUD_APP_URL) == 0);

    assert(jetkvm_cloud_config_set_registration(
               &config, "0123456789abcdef0123456789abcdef01234567",
               "client.apps.googleusercontent.com:123456789", "") == ESP_OK);
    assert(jetkvm_cloud_config_is_registered(&config));
    assert(config.oidc_issuer[0] == '\0');
    jetkvm_cloud_config_clear_registration(&config);
    assert(jetkvm_cloud_config_validate(&config));
    assert(!jetkvm_cloud_config_is_registered(&config));
}

static void test_oidc_issuer(void)
{
    jetkvm_cloud_config_t config;
    jetkvm_cloud_config_defaults(&config);
    assert(jetkvm_cloud_config_set_registration(
               &config, "token", "cloud-client:user-1",
               "http://dex.home.arpa:5556/dex") == ESP_OK);
    assert(jetkvm_cloud_config_is_registered(&config));
    assert(strcmp(config.oidc_issuer, "http://dex.home.arpa:5556/dex") == 0);
    jetkvm_cloud_config_clear_registration(&config);
    assert(config.oidc_issuer[0] == '\0');

    static const char *const refused[] = {
        "accounts.google.com", "ftp://issuer.example", "https://",
        "javascript:alert(1)", "://issuer", "https://user@issuer.example",
        "https://issuer.example/?x=1", "https://issuer.example/#x",
        "https://issuer.example/with space",
    };
    for (size_t i = 0U; i < sizeof(refused) / sizeof(*refused); ++i) {
        assert(!jetkvm_cloud_config_oidc_issuer_valid(refused[i]));
        jetkvm_cloud_config_t snapshot = config;
        assert(jetkvm_cloud_config_set_registration(
                   &config, "token", "cloud-client:user-1", refused[i]) ==
               ESP_ERR_INVALID_ARG);
        assert(memcmp(&config, &snapshot, sizeof(config)) == 0);
    }

    char long_issuer[JETKVM_CLOUD_OIDC_ISSUER_CAPACITY + 1U];
    memcpy(long_issuer, "https://", 8U);
    memset(long_issuer + 8, 'a', sizeof(long_issuer) - 9U);
    long_issuer[sizeof(long_issuer) - 1U] = '\0';
    assert(jetkvm_cloud_config_set_registration(
               &config, "token", "cloud-client:user-1", long_issuer) ==
           ESP_ERR_INVALID_ARG);
    long_issuer[sizeof(long_issuer) - 2U] = '\0';
    assert(jetkvm_cloud_config_set_registration(
               &config, "token", "cloud-client:user-1", long_issuer) ==
           ESP_OK);

    jetkvm_cloud_config_defaults(&config);
    memcpy(config.oidc_issuer, "https://issuer.example",
           sizeof("https://issuer.example"));
    assert(!jetkvm_cloud_config_validate(&config));
}

static void test_urls_and_header_injection(void)
{
    jetkvm_cloud_config_t config;
    jetkvm_cloud_config_defaults(&config);
    assert(jetkvm_cloud_config_set_urls(
               &config, "https://cloud.example.test/base",
               "http://app.example.test:8080") == ESP_OK);
    assert(strcmp(config.cloud_url, "https://cloud.example.test/base") == 0);

    jetkvm_cloud_config_t snapshot = config;
    assert(jetkvm_cloud_config_set_urls(
               &config, "wss://cloud.example.test",
               "https://app.example.test") == ESP_ERR_INVALID_ARG);
    assert(memcmp(&config, &snapshot, sizeof(config)) == 0);
    assert(jetkvm_cloud_config_set_urls(
               &config, "https://cloud.example.test\r\nX-Evil: yes",
               "https://app.example.test") == ESP_ERR_INVALID_ARG);
    assert(jetkvm_cloud_config_set_urls(
               &config, "https://user@cloud.example.test",
               "https://app.example.test") == ESP_ERR_INVALID_ARG);
    assert(jetkvm_cloud_config_set_urls(
               &config, "https://cloud.example.test/\"quoted",
               "https://app.example.test") == ESP_ERR_INVALID_ARG);
    assert(jetkvm_cloud_config_set_registration(
               &config, "token\r\nX-Evil: yes", "aud:sub", "") ==
           ESP_ERR_INVALID_ARG);
}

static void test_pair_and_bounds(void)
{
    jetkvm_cloud_config_t config;
    jetkvm_cloud_config_defaults(&config);
    memcpy(config.cloud_token, "token", sizeof("token"));
    assert(!jetkvm_cloud_config_validate(&config));

    char oversized[JETKVM_CLOUD_TOKEN_CAPACITY + 1U];
    memset(oversized, 'a', sizeof(oversized));
    oversized[sizeof(oversized) - 1U] = '\0';
    assert(jetkvm_cloud_config_set_registration(
               &config, oversized, "aud:sub", "") == ESP_ERR_INVALID_ARG);

    jetkvm_cloud_config_defaults(&config);
    config.schema_version++;
    assert(!jetkvm_cloud_config_validate(&config));
}

int main(void)
{
    test_defaults_and_registration();
    test_urls_and_header_injection();
    test_pair_and_bounds();
    test_oidc_issuer();
    puts("JetKVM cloud configuration core: OK");
    return 0;
}
