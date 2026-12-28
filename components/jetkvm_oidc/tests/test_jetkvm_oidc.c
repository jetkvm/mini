/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: MIT
 */

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fixtures.h"
#include "jetkvm_oidc_core.h"

#define TEST_NOW 1700000000LL
#define TOKEN_CAPACITY (JETKVM_OIDC_MAX_TOKEN_BYTES + 1U)

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",                 \
                    __FILE__, __LINE__, #condition);                         \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

#define SESSION_IDENTITY "primary-client:subject-123"
#define MAX_FETCHES 8U

typedef struct {
    const char *jwks;
    const char *discovery;
    uint32_t max_age_s;
    jetkvm_oidc_status_t fetch_status;
    unsigned fetch_count;
    unsigned release_count;
    char urls[MAX_FETCHES][JETKVM_OIDC_MAX_URL_BYTES + 1U];
} fake_jwks_t;

static char *base64url_encode(const uint8_t *source, size_t length)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t output_length = (length / 3U) * 4U;
    if (length % 3U == 1U) {
        output_length += 2U;
    } else if (length % 3U == 2U) {
        output_length += 3U;
    }
    char *output = calloc(output_length + 1U, 1U);
    CHECK(output != NULL);
    size_t input = 0U;
    size_t cursor = 0U;
    while (input + 3U <= length) {
        uint32_t value = ((uint32_t)source[input] << 16U) |
                         ((uint32_t)source[input + 1U] << 8U) |
                         source[input + 2U];
        output[cursor++] = alphabet[(value >> 18U) & 63U];
        output[cursor++] = alphabet[(value >> 12U) & 63U];
        output[cursor++] = alphabet[(value >> 6U) & 63U];
        output[cursor++] = alphabet[value & 63U];
        input += 3U;
    }
    if (length - input == 1U) {
        uint32_t value = (uint32_t)source[input] << 16U;
        output[cursor++] = alphabet[(value >> 18U) & 63U];
        output[cursor++] = alphabet[(value >> 12U) & 63U];
    } else if (length - input == 2U) {
        uint32_t value = ((uint32_t)source[input] << 16U) |
                         ((uint32_t)source[input + 1U] << 8U);
        output[cursor++] = alphabet[(value >> 18U) & 63U];
        output[cursor++] = alphabet[(value >> 12U) & 63U];
        output[cursor++] = alphabet[(value >> 6U) & 63U];
    }
    CHECK(cursor == output_length);
    return output;
}

static EVP_PKEY *fixture_private_key(void)
{
    BIO *bio = BIO_new_mem_buf(OIDC_FIXTURE_PRIVATE_KEY, -1);
    CHECK(bio != NULL);
    EVP_PKEY *key = PEM_read_bio_PrivateKey(bio, NULL, NULL, NULL);
    BIO_free(bio);
    CHECK(key != NULL);
    return key;
}

static char *make_token(const char *header_json, const char *claims_json)
{
    char *header = base64url_encode((const uint8_t *)header_json,
                                    strlen(header_json));
    char *claims = base64url_encode((const uint8_t *)claims_json,
                                    strlen(claims_json));
    size_t signing_length = strlen(header) + 1U + strlen(claims);
    char *signing_input = calloc(signing_length + 1U, 1U);
    CHECK(signing_input != NULL);
    CHECK((size_t)snprintf(signing_input, signing_length + 1U,
                           "%s.%s", header, claims) == signing_length);

    EVP_PKEY *private_key = fixture_private_key();
    EVP_MD_CTX *digest = EVP_MD_CTX_new();
    CHECK(digest != NULL);
    CHECK(EVP_DigestSignInit(digest, NULL, EVP_sha256(), NULL,
                             private_key) == 1);
    size_t signature_length = 0U;
    CHECK(EVP_DigestSign(digest, NULL, &signature_length,
                         (const uint8_t *)signing_input,
                         signing_length) == 1);
    uint8_t *signature = malloc(signature_length);
    CHECK(signature != NULL);
    CHECK(EVP_DigestSign(digest, signature, &signature_length,
                         (const uint8_t *)signing_input,
                         signing_length) == 1);
    char *encoded_signature = base64url_encode(signature, signature_length);

    size_t token_length = signing_length + 1U + strlen(encoded_signature);
    CHECK(token_length <= JETKVM_OIDC_MAX_TOKEN_BYTES);
    char *token = calloc(token_length + 1U, 1U);
    CHECK(token != NULL);
    CHECK((size_t)snprintf(token, token_length + 1U, "%s.%s",
                           signing_input, encoded_signature) == token_length);

    EVP_MD_CTX_free(digest);
    EVP_PKEY_free(private_key);
    free(signature);
    free(encoded_signature);
    free(signing_input);
    free(claims);
    free(header);
    return token;
}

static char *make_standard_token(const char *kid, const char *claims)
{
    char header[256];
    int written = snprintf(header, sizeof(header),
                           "{\"alg\":\"RS256\",\"typ\":\"JWT\",\"kid\":\"%s\"}",
                           kid);
    CHECK(written > 0 && (size_t)written < sizeof(header));
    return make_token(header, claims);
}

static jetkvm_oidc_status_t openssl_verify(
    void *context, const jetkvm_oidc_jwk_t *key,
    const uint8_t *message, size_t message_length,
    const uint8_t *signature, size_t signature_length)
{
    (void)context;
    BIGNUM *modulus = BN_bin2bn(key->modulus, (int)key->modulus_length, NULL);
    BIGNUM *exponent = BN_bin2bn(key->exponent,
                                 (int)key->exponent_length, NULL);
    OSSL_PARAM_BLD *builder = OSSL_PARAM_BLD_new();
    CHECK(modulus != NULL && exponent != NULL && builder != NULL);
    CHECK(OSSL_PARAM_BLD_push_BN(builder, OSSL_PKEY_PARAM_RSA_N,
                                 modulus) == 1);
    CHECK(OSSL_PARAM_BLD_push_BN(builder, OSSL_PKEY_PARAM_RSA_E,
                                 exponent) == 1);
    OSSL_PARAM *parameters = OSSL_PARAM_BLD_to_param(builder);
    CHECK(parameters != NULL);
    EVP_PKEY_CTX *key_context = EVP_PKEY_CTX_new_from_name(NULL, "RSA", NULL);
    CHECK(key_context != NULL && EVP_PKEY_fromdata_init(key_context) == 1);
    EVP_PKEY *public_key = NULL;
    CHECK(EVP_PKEY_fromdata(key_context, &public_key,
                            EVP_PKEY_PUBLIC_KEY, parameters) == 1);
    EVP_MD_CTX *digest = EVP_MD_CTX_new();
    CHECK(digest != NULL);
    CHECK(EVP_DigestVerifyInit(digest, NULL, EVP_sha256(), NULL,
                               public_key) == 1);
    int verified = EVP_DigestVerify(digest, signature, signature_length,
                                    message, message_length);

    EVP_MD_CTX_free(digest);
    EVP_PKEY_free(public_key);
    EVP_PKEY_CTX_free(key_context);
    OSSL_PARAM_free(parameters);
    OSSL_PARAM_BLD_free(builder);
    BN_free(exponent);
    BN_free(modulus);
    return verified == 1 ? JETKVM_OIDC_OK
                         : JETKVM_OIDC_INVALID_SIGNATURE;
}

static bool ends_with(const char *value, const char *suffix)
{
    size_t length = strlen(value);
    size_t suffix_length = strlen(suffix);
    return length >= suffix_length &&
           strcmp(value + length - suffix_length, suffix) == 0;
}

static jetkvm_oidc_status_t fake_fetch(
    void *context, const char *url, size_t max_bytes,
    jetkvm_oidc_document_t *response)
{
    fake_jwks_t *fake = context;
    CHECK(fake->fetch_count < MAX_FETCHES);
    CHECK(strlen(url) <= JETKVM_OIDC_MAX_URL_BYTES);
    strcpy(fake->urls[fake->fetch_count++], url);
    if (fake->fetch_status != JETKVM_OIDC_OK) {
        return fake->fetch_status;
    }
    bool discovery = ends_with(url, JETKVM_OIDC_DISCOVERY_PATH);
    CHECK(max_bytes == (discovery ? JETKVM_OIDC_MAX_DISCOVERY_BYTES
                                  : JETKVM_OIDC_MAX_JWKS_BYTES));
    const char *document = discovery ? fake->discovery : fake->jwks;
    if (!document || strlen(document) > max_bytes) {
        return JETKVM_OIDC_JWKS_UNAVAILABLE;
    }
    response->data = document;
    response->length = strlen(document);
    response->max_age_s = discovery ? JETKVM_OIDC_JWKS_TTL_UNSPECIFIED
                                    : fake->max_age_s;
    return JETKVM_OIDC_OK;
}

static void fake_release(void *context,
                         jetkvm_oidc_document_t *response)
{
    fake_jwks_t *fake = context;
    ++fake->release_count;
    memset(response, 0, sizeof(*response));
}

static void init_validator(jetkvm_oidc_core_validator_t *validator,
                           fake_jwks_t *fake)
{
    jetkvm_oidc_core_config_t config;
    jetkvm_oidc_core_default_config(&config);
    CHECK(jetkvm_oidc_core_validator_init(
              validator, &config, fake_fetch, fake_release, fake,
              openssl_verify, NULL) == JETKVM_OIDC_OK);
}

static const char valid_string_audience_claims[] =
    "{\"iss\":\"https://accounts.google.com\","
    "\"sub\":\"subject-123\",\"aud\":\"primary-client\","
    "\"iat\":1699999900,\"exp\":1700003600}";

static const char valid_array_audience_claims[] =
    "{\"iss\":\"https://accounts.google.com\","
    "\"sub\":\"subject-123\","
    "\"aud\":[\"primary-client\",\"registration-client\"],"
    "\"iat\":1699999900,\"exp\":1700003600}";

static void test_upstream_registration_and_session_semantics(void)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .max_age_s = 3600U,
        .fetch_status = JETKVM_OIDC_OK,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char *token = make_standard_token(OIDC_FIXTURE_KID,
                                      valid_array_audience_claims);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_REGISTRATION,
              token, strlen(token), "", "registration-client",
              TEST_NOW, 1000U, identity, sizeof(identity)) ==
          JETKVM_OIDC_OK);
    CHECK(strcmp(identity, "registration-client:subject-123") == 0);
    CHECK(fake.fetch_count == 1U && fake.release_count == 1U);

    memset(identity, 0xa5, sizeof(identity));
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_SESSION,
              token, strlen(token), "", SESSION_IDENTITY,
              TEST_NOW, 2000U, identity, sizeof(identity)) ==
          JETKVM_OIDC_OK);
    CHECK(strcmp(identity, "primary-client:subject-123") == 0);
    CHECK(fake.fetch_count == 1U);

    memset(identity, 0xa5, sizeof(identity));
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_REGISTRATION,
              token, strlen(token), "", "wrong-client",
              TEST_NOW, 3000U, identity, sizeof(identity)) ==
          JETKVM_OIDC_INVALID_AUDIENCE);
    CHECK(identity[0] == '\0' && fake.fetch_count == 1U);
    free(token);
}

static jetkvm_oidc_status_t validate_claims_fixture(const char *claims,
                                                     int64_t now)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .max_age_s = 3600U,
        .fetch_status = JETKVM_OIDC_OK,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char *token = make_standard_token(OIDC_FIXTURE_KID, claims);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY] = "must-clear";
    jetkvm_oidc_status_t status = jetkvm_oidc_core_validate_at(
        &validator, JETKVM_OIDC_SESSION, token, strlen(token), "", "a:s",
        now, 0U, identity, sizeof(identity));
    if (status != JETKVM_OIDC_OK) {
        CHECK(identity[0] == '\0');
    }
    free(token);
    return status;
}

static void test_claim_validation(void)
{
    CHECK(validate_claims_fixture(
              "{\"iss\":\"https://evil.example\",\"sub\":\"s\","
              "\"aud\":\"a\",\"iat\":1699999900,\"exp\":1700003600}",
              TEST_NOW) == JETKVM_OIDC_INVALID_ISSUER);
    CHECK(validate_claims_fixture(
              "{\"iss\":\"accounts.google.com\",\"sub\":\"s\","
              "\"aud\":\"a\",\"iat\":1699999900,\"exp\":1700003600}",
              TEST_NOW) == JETKVM_OIDC_OK);
    CHECK(validate_claims_fixture(
              "{\"iss\":\"https://accounts.google.com\",\"sub\":\"s\","
              "\"aud\":\"a\",\"iat\":1699990000,\"exp\":1699999939}",
              TEST_NOW) == JETKVM_OIDC_TOKEN_EXPIRED);
    CHECK(validate_claims_fixture(
              "{\"iss\":\"https://accounts.google.com\",\"sub\":\"s\","
              "\"aud\":\"a\",\"iat\":1700000061,\"exp\":1700003600}",
              TEST_NOW) == JETKVM_OIDC_TOKEN_NOT_YET_VALID);
    CHECK(validate_claims_fixture(
              "{\"iss\":\"https://accounts.google.com\",\"sub\":\"s\","
              "\"aud\":\"a\",\"iat\":1700000100,\"exp\":1700000001}",
              TEST_NOW) == JETKVM_OIDC_INVALID_TIME);
    CHECK(validate_claims_fixture(
              "{\"iss\":\"https://accounts.google.com\",\"sub\":\"s\","
              "\"aud\":\"a\",\"exp\":1700003600}",
              TEST_NOW) == JETKVM_OIDC_MISSING_CLAIM);
    CHECK(validate_claims_fixture(valid_string_audience_claims, 1000) ==
          JETKVM_OIDC_CLOCK_NOT_READY);
    CHECK(validate_claims_fixture(
              "{\"iss\":\"https://accounts.google.com\",\"sub\":\"s\","
              "\"aud\":\"a\",\"iat\":1699999900,\"exp\":1700003600,"
              "\"nbf\":1700000301}",
              TEST_NOW) == JETKVM_OIDC_TOKEN_NOT_YET_VALID);
    CHECK(validate_claims_fixture(
              "{\"iss\":\"https://accounts.google.com\",\"sub\":\"s\","
              "\"aud\":\"a\",\"iat\":1699999900,\"exp\":1700003600,"
              "\"nbf\":1700000300}",
              TEST_NOW) == JETKVM_OIDC_OK);
}

static void test_json_prescan_rejects_hostile_inputs(void)
{
    static const char deep_claims[] =
        "{\"iss\":\"https://accounts.google.com\",\"sub\":\"s\","
        "\"aud\":\"a\",\"iat\":1699999900,\"exp\":1700003600,"
        "\"x\":{\"a\":{\"b\":{\"c\":{\"d\":{\"e\":{\"f\":{\"g\":{\"h\":1}}}}}}}}}";
    char *token = make_standard_token(OIDC_FIXTURE_KID, deep_claims);
    CHECK(jetkvm_oidc_parse_token(token, strlen(token),
                                  &(jetkvm_oidc_token_t){ 0 }) ==
          JETKVM_OIDC_MALFORMED_TOKEN);
    free(token);

    static const char nul_claims[] =
        "{\"iss\":\"https://accounts.google.com\","
        "\"sub\":\"safe\\u0000suffix\",\"aud\":\"a\","
        "\"iat\":1699999900,\"exp\":1700003600}";
    token = make_standard_token(OIDC_FIXTURE_KID, nul_claims);
    CHECK(jetkvm_oidc_parse_token(token, strlen(token),
                                  &(jetkvm_oidc_token_t){ 0 }) ==
          JETKVM_OIDC_MALFORMED_TOKEN);
    free(token);

    static const char invalid_utf8_claims[] =
        "{\"iss\":\"https://accounts.google.com\",\"sub\":\"\xc0\xaf\","
        "\"aud\":\"a\",\"iat\":1699999900,\"exp\":1700003600}";
    token = make_standard_token(OIDC_FIXTURE_KID, invalid_utf8_claims);
    CHECK(jetkvm_oidc_parse_token(token, strlen(token),
                                  &(jetkvm_oidc_token_t){ 0 }) ==
          JETKVM_OIDC_MALFORMED_TOKEN);
    free(token);

    static const char lone_surrogate_claims[] =
        "{\"iss\":\"https://accounts.google.com\","
        "\"sub\":\"bad\\ud800\",\"aud\":\"a\","
        "\"iat\":1699999900,\"exp\":1700003600}";
    token = make_standard_token(OIDC_FIXTURE_KID,
                                lone_surrogate_claims);
    CHECK(jetkvm_oidc_parse_token(token, strlen(token),
                                  &(jetkvm_oidc_token_t){ 0 }) ==
          JETKVM_OIDC_MALFORMED_TOKEN);
    free(token);
}

static void test_signature_and_header_rejection(void)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .max_age_s = 3600U,
        .fetch_status = JETKVM_OIDC_OK,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY] = { 0 };

    char *token = make_standard_token(OIDC_FIXTURE_KID,
                                      valid_string_audience_claims);
    char *signature = strrchr(token, '.');
    CHECK(signature != NULL && signature[1] != '\0');
    signature[1] = signature[1] == 'A' ? 'B' : 'A';
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_SESSION, token, strlen(token), "", SESSION_IDENTITY,
              TEST_NOW, 0U, identity, sizeof(identity)) ==
          JETKVM_OIDC_INVALID_SIGNATURE);
    CHECK(identity[0] == '\0');
    free(token);

    token = make_token(
        "{\"alg\":\"HS256\",\"typ\":\"JWT\",\"kid\":\"fixture-key-2026\"}",
        valid_string_audience_claims);
    CHECK(jetkvm_oidc_parse_token(token, strlen(token),
                                  &(jetkvm_oidc_token_t){ 0 }) ==
          JETKVM_OIDC_UNSUPPORTED_ALGORITHM);
    free(token);

    token = make_token(
        "{\"alg\":\"RS256\",\"alg\":\"RS256\",\"kid\":\"fixture-key-2026\"}",
        valid_string_audience_claims);
    CHECK(jetkvm_oidc_parse_token(token, strlen(token),
                                  &(jetkvm_oidc_token_t){ 0 }) ==
          JETKVM_OIDC_UNSUPPORTED_ALGORITHM);
    free(token);

    token = make_standard_token(
        OIDC_FIXTURE_KID,
        "{\"iss\":\"https://accounts.google.com\","
        "\"iss\":\"https://accounts.google.com\",\"sub\":\"s\","
        "\"aud\":\"a\",\"iat\":1699999900,\"exp\":1700003600}");
    CHECK(jetkvm_oidc_parse_token(token, strlen(token),
                                  &(jetkvm_oidc_token_t){ 0 }) ==
          JETKVM_OIDC_MISSING_CLAIM);
    free(token);
}

static void test_jwks_validation_and_cache_headers(void)
{
    jetkvm_oidc_jwk_t keys[JETKVM_OIDC_MAX_KEYS];
    size_t count = 0U;
    CHECK(jetkvm_oidc_parse_jwks(
              OIDC_FIXTURE_JWKS, strlen(OIDC_FIXTURE_JWKS),
              keys, JETKVM_OIDC_MAX_KEYS, &count) == JETKVM_OIDC_OK);
    CHECK(count == 1U);
    CHECK(strcmp(keys[0].kid, OIDC_FIXTURE_KID) == 0);
    CHECK(keys[0].modulus_length == 256U);
    CHECK(keys[0].exponent_length == 3U);
    CHECK(jetkvm_oidc_find_key(keys, count, OIDC_FIXTURE_KID) == &keys[0]);
    CHECK(jetkvm_oidc_find_key(keys, count, "missing") == NULL);

    /* Google serves the document indented and ending in a newline. */
    static const char formatted_jwks[] =
        "{\n  \"keys\": [\n    {\n      \"kty\": \"RSA\",\n"
        "      \"kid\": \"" OIDC_FIXTURE_KID "\",\n"
        "      \"n\": \"" OIDC_FIXTURE_MODULUS "\",\n"
        "      \"e\": \"AQAB\"\n    }\n  ]\n}\r\n";
    CHECK(jetkvm_oidc_parse_jwks(
              formatted_jwks, strlen(formatted_jwks),
              keys, JETKVM_OIDC_MAX_KEYS, &count) == JETKVM_OIDC_OK);
    CHECK(count == 1U);
    static const char trailing_garbage_jwks[] =
        "{\"keys\":[{\"kty\":\"RSA\",\"kid\":\"" OIDC_FIXTURE_KID
        "\",\"n\":\"" OIDC_FIXTURE_MODULUS "\",\"e\":\"AQAB\"}]}\nx";
    CHECK(jetkvm_oidc_parse_jwks(
              trailing_garbage_jwks, strlen(trailing_garbage_jwks),
              keys, JETKVM_OIDC_MAX_KEYS, &count) ==
          JETKVM_OIDC_INVALID_JWKS);

    static const char duplicate_jwks[] =
        "{\"keys\":["
        "{\"kty\":\"RSA\",\"kid\":\"same\",\"n\":\""
        OIDC_FIXTURE_MODULUS "\",\"e\":\"AQAB\"},"
        "{\"kty\":\"RSA\",\"kid\":\"same\",\"n\":\""
        OIDC_FIXTURE_MODULUS "\",\"e\":\"AQAB\"}]}";
    CHECK(jetkvm_oidc_parse_jwks(
              duplicate_jwks, strlen(duplicate_jwks),
              keys, JETKVM_OIDC_MAX_KEYS, &count) ==
          JETKVM_OIDC_INVALID_JWKS);
    CHECK(count == 0U);

    uint32_t max_age = 0U;
    static const char cache_control[] = "public, max-age=3600, must-revalidate";
    CHECK(jetkvm_oidc_parse_cache_max_age(
              cache_control, strlen(cache_control), &max_age));
    CHECK(max_age == 3600U);
    static const char quoted[] = "MAX-AGE=\"42\"";
    CHECK(jetkvm_oidc_parse_cache_max_age(
              quoted, strlen(quoted), &max_age));
    CHECK(max_age == 42U);
    static const char duplicate[] = "max-age=1,max-age=2";
    CHECK(!jetkvm_oidc_parse_cache_max_age(
              duplicate, strlen(duplicate), &max_age));
    static const char overflow[] = "max-age=4294967296";
    CHECK(!jetkvm_oidc_parse_cache_max_age(
              overflow, strlen(overflow), &max_age));
    static const char unknown_quoted[] =
        "private-extension=\"a,b\", max-age=7";
    CHECK(jetkvm_oidc_parse_cache_max_age(
              unknown_quoted, strlen(unknown_quoted), &max_age));
    CHECK(max_age == 7U);
}

static void test_cache_and_kid_rotation(void)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .max_age_s = 3600U,
        .fetch_status = JETKVM_OIDC_OK,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];
    char *token = make_standard_token(OIDC_FIXTURE_KID,
                                      valid_string_audience_claims);
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_SESSION, token, strlen(token), "", SESSION_IDENTITY,
              TEST_NOW, 0U, identity, sizeof(identity)) == JETKVM_OIDC_OK);
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_SESSION, token, strlen(token), "", SESSION_IDENTITY,
              TEST_NOW, 1000U, identity, sizeof(identity)) == JETKVM_OIDC_OK);
    CHECK(fake.fetch_count == 1U);

    char *rotated = make_standard_token(OIDC_FIXTURE_NEW_KID,
                                        valid_string_audience_claims);
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_SESSION,
              rotated, strlen(rotated), "", SESSION_IDENTITY,
              TEST_NOW, 2000U, identity, sizeof(identity)) ==
          JETKVM_OIDC_KEY_NOT_FOUND);
    CHECK(fake.fetch_count == 1U);
    fake.jwks = OIDC_FIXTURE_ROTATED_JWKS;
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_SESSION,
              rotated, strlen(rotated), "", SESSION_IDENTITY,
              TEST_NOW, 30000U, identity, sizeof(identity)) ==
          JETKVM_OIDC_OK);
    CHECK(fake.fetch_count == 2U);
    free(rotated);
    free(token);
}

static void test_expired_cache_is_not_used_stale(void)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .max_age_s = 1U,
        .fetch_status = JETKVM_OIDC_OK,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];
    char *token = make_standard_token(OIDC_FIXTURE_KID,
                                      valid_string_audience_claims);
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_SESSION, token, strlen(token), "", SESSION_IDENTITY,
              TEST_NOW, 0U, identity, sizeof(identity)) == JETKVM_OIDC_OK);
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_SESSION, token, strlen(token), "", SESSION_IDENTITY,
              TEST_NOW, 1001U, identity, sizeof(identity)) ==
          JETKVM_OIDC_JWKS_UNAVAILABLE);
    CHECK(fake.fetch_count == 1U);
    CHECK(jetkvm_oidc_core_validate_at(
              &validator, JETKVM_OIDC_SESSION, token, strlen(token), "", SESSION_IDENTITY,
              TEST_NOW, 30000U, identity, sizeof(identity)) ==
          JETKVM_OIDC_OK);
    CHECK(fake.fetch_count == 2U);
    free(token);
}


#define PROVIDER_ISSUER "https://auth.example.com/application/o/jetkvm/"
#define PROVIDER_DISCOVERY_URL \
    "https://auth.example.com/application/o/jetkvm" \
    JETKVM_OIDC_DISCOVERY_PATH
#define PROVIDER_JWKS_URL "https://auth.example.com/application/o/jetkvm/jwks/"
#define PROVIDER_DISCOVERY                                                \
    "{\"issuer\":\"" PROVIDER_ISSUER "\","                              \
    "\"jwks_uri\":\"" PROVIDER_JWKS_URL "\","                           \
    "\"id_token_signing_alg_values_supported\":[\"RS256\"]}\n"

static char *provider_token(const char *issuer, const char *audience_json,
                            const char *subject)
{
    char claims[1024];
    int written = snprintf(
        claims, sizeof(claims),
        "{\"iss\":\"%s\",\"sub\":\"%s\",\"aud\":%s,"
        "\"iat\":1699999900,\"exp\":1700003600}",
        issuer, subject, audience_json);
    CHECK(written > 0 && (size_t)written < sizeof(claims));
    return make_standard_token(OIDC_FIXTURE_KID, claims);
}

static jetkvm_oidc_status_t validate_with(
    jetkvm_oidc_core_validator_t *validator,
    jetkvm_oidc_validation_mode_t mode, const char *token,
    const char *issuer, const char *expected, uint64_t now_ms,
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY])
{
    return jetkvm_oidc_core_validate_at(
        validator, mode, token, strlen(token), issuer, expected,
        TEST_NOW, now_ms, identity, JETKVM_OIDC_IDENTITY_CAPACITY);
}

static void test_other_issuer_from_discovery_to_session(void)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .discovery = PROVIDER_DISCOVERY,
        .max_age_s = 3600U,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];

    char *login = provider_token(PROVIDER_ISSUER, "\"cloud-client\"",
                                 "user-1");
    CHECK(validate_with(&validator, JETKVM_OIDC_REGISTRATION, login,
                        PROVIDER_ISSUER, "cloud-client", 0U, identity) ==
          JETKVM_OIDC_OK);
    CHECK(strcmp(identity, "cloud-client:user-1") == 0);
    CHECK(fake.fetch_count == 2U);
    CHECK(strcmp(fake.urls[0], PROVIDER_DISCOVERY_URL) == 0);
    CHECK(strcmp(fake.urls[1], PROVIDER_JWKS_URL) == 0);
    CHECK(fake.release_count == 2U);

    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, login,
                        PROVIDER_ISSUER, "cloud-client:user-1", 1000U,
                        identity) == JETKVM_OIDC_OK);
    CHECK(strcmp(identity, "cloud-client:user-1") == 0);
    CHECK(fake.fetch_count == 2U);

    char *google = provider_token(JETKVM_OIDC_GOOGLE_ISSUER,
                                  "\"cloud-client\"", "user-1");
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, google,
                        PROVIDER_ISSUER, "cloud-client:user-1", 2000U,
                        identity) == JETKVM_OIDC_INVALID_ISSUER);
    char *no_slash = provider_token(
        "https://auth.example.com/application/o/jetkvm",
        "\"cloud-client\"", "user-1");
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, no_slash,
                        PROVIDER_ISSUER, "cloud-client:user-1", 3000U,
                        identity) == JETKVM_OIDC_INVALID_ISSUER);
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, login,
                        "", "cloud-client:user-1", 4000U, identity) ==
          JETKVM_OIDC_INVALID_ISSUER);
    CHECK(fake.fetch_count == 2U);
    free(no_slash);
    free(google);
    free(login);
}

static void test_google_makes_no_discovery_request(void)
{
    static const char *const google_issuers[] = {
        "", NULL, JETKVM_OIDC_GOOGLE_ISSUER,
    };
    char *token = make_standard_token(OIDC_FIXTURE_KID,
                                      valid_string_audience_claims);
    char *legacy = provider_token(JETKVM_OIDC_GOOGLE_ISSUER_LEGACY,
                                  "\"primary-client\"", "subject-123");
    for (size_t i = 0U; i < sizeof(google_issuers) / sizeof(*google_issuers);
         ++i) {
        fake_jwks_t fake = {
            .jwks = OIDC_FIXTURE_JWKS,
            .discovery = PROVIDER_DISCOVERY,
            .max_age_s = 3600U,
        };
        jetkvm_oidc_core_validator_t validator;
        init_validator(&validator, &fake);
        char identity[JETKVM_OIDC_IDENTITY_CAPACITY];
        CHECK(validate_with(&validator, JETKVM_OIDC_REGISTRATION, token,
                            google_issuers[i], "primary-client", 0U,
                            identity) == JETKVM_OIDC_OK);
        CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, legacy,
                            google_issuers[i], SESSION_IDENTITY, 1000U,
                            identity) == JETKVM_OIDC_OK);
        CHECK(fake.fetch_count == 1U);
        CHECK(strcmp(fake.urls[0], JETKVM_OIDC_GOOGLE_JWKS_URL) == 0);
    }
    free(legacy);
    free(token);
}

static void test_discovery_that_names_another_issuer_is_refused(void)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .discovery =
            "{\"issuer\":\"https://auth.example.com/application/o/jetkvm\","
            "\"jwks_uri\":\"" PROVIDER_JWKS_URL "\"}",
        .max_age_s = 3600U,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];
    char *login = provider_token(PROVIDER_ISSUER, "\"cloud-client\"",
                                 "user-1");
    CHECK(validate_with(&validator, JETKVM_OIDC_REGISTRATION, login,
                        PROVIDER_ISSUER, "cloud-client", 0U, identity) ==
          JETKVM_OIDC_INVALID_DISCOVERY);
    CHECK(identity[0] == '\0');
    CHECK(fake.fetch_count == 1U && fake.release_count == 1U);
    free(login);
}

static void test_discovery_documents_are_checked_strictly(void)
{
    static const char *const refused[] = {
        "",
        "not json",
        "[\"" PROVIDER_ISSUER "\"]",
        "{\"issuer\":\"" PROVIDER_ISSUER "\"}",
        "{\"jwks_uri\":\"" PROVIDER_JWKS_URL "\"}",
        "{\"issuer\":\"" PROVIDER_ISSUER "\",\"jwks_uri\":\""
        PROVIDER_JWKS_URL "\"} x",
        "{\"issuer\":\"" PROVIDER_ISSUER "\",\"issuer\":\"" PROVIDER_ISSUER
        "\",\"jwks_uri\":\"" PROVIDER_JWKS_URL "\"}",
        "{\"issuer\":\"" PROVIDER_ISSUER "\",\"jwks_uri\":\""
        PROVIDER_JWKS_URL "\",\"jwks_uri\":\"" PROVIDER_JWKS_URL "\"}",
        "{\"issuer\":42,\"jwks_uri\":\"" PROVIDER_JWKS_URL "\"}",
        "{\"issuer\":\"" PROVIDER_ISSUER "\",\"jwks_uri\":7}",
        "{\"issuer\":\"" PROVIDER_ISSUER "\",\"jwks_uri\":\"\"}",
        "{\"issuer\":\"" PROVIDER_ISSUER "\","
        "\"jwks_uri\":\"ftp://auth.example.com/keys\"}",
        "{\"issuer\":\"" PROVIDER_ISSUER "\","
        "\"jwks_uri\":\"https:///keys\"}",
        "{\"issuer\":\"" PROVIDER_ISSUER "\","
        "\"jwks_uri\":\"https://auth.example.com/my keys\"}",
        "{\"issuer\":\"" PROVIDER_ISSUER "\",\"jwks_uri\":\""
        PROVIDER_JWKS_URL "\",\"x\":{\"a\":{\"b\":{\"c\":{\"d\":{\"e\":"
        "{\"f\":{\"g\":{\"h\":1}}}}}}}}}",
    };
    char jwks_uri[JETKVM_OIDC_MAX_URL_BYTES + 1U];
    for (size_t i = 0U; i < sizeof(refused) / sizeof(*refused); ++i) {
        strcpy(jwks_uri, "must-clear");
        CHECK(jetkvm_oidc_parse_discovery(
                  refused[i], strlen(refused[i]), PROVIDER_ISSUER,
                  jwks_uri, sizeof(jwks_uri)) ==
              JETKVM_OIDC_INVALID_DISCOVERY);
        CHECK(jwks_uri[0] == '\0');
    }

    static const char with_nul[] =
        "{\"issuer\":\"" PROVIDER_ISSUER "\",\"jwks_uri\":\""
        PROVIDER_JWKS_URL "\"}";
    char copy[sizeof(with_nul)];
    memcpy(copy, with_nul, sizeof(with_nul));
    copy[3] = '\0';
    CHECK(jetkvm_oidc_parse_discovery(copy, sizeof(copy) - 1U,
                                      PROVIDER_ISSUER, jwks_uri,
                                      sizeof(jwks_uri)) ==
          JETKVM_OIDC_INVALID_DISCOVERY);

    const size_t large = JETKVM_OIDC_MAX_DISCOVERY_BYTES + 1U;
    char *padded = malloc(large + 1U);
    CHECK(padded != NULL);
    int head = snprintf(padded, large + 1U, "%s", with_nul);
    CHECK(head > 0);
    memset(padded + head - 1, ' ', large - (size_t)head);
    padded[large - 1U] = '}';
    padded[large] = '\0';
    CHECK(jetkvm_oidc_parse_discovery(padded, large, PROVIDER_ISSUER,
                                      jwks_uri, sizeof(jwks_uri)) ==
          JETKVM_OIDC_INVALID_DISCOVERY);
    CHECK(jetkvm_oidc_parse_discovery(padded + 1, large - 1U, PROVIDER_ISSUER,
                                      jwks_uri, sizeof(jwks_uri)) ==
          JETKVM_OIDC_INVALID_DISCOVERY);
    padded[0] = '{';
    CHECK(jetkvm_oidc_parse_discovery(padded, large - 1U, PROVIDER_ISSUER,
                                      jwks_uri, sizeof(jwks_uri)) ==
          JETKVM_OIDC_INVALID_DISCOVERY);
    free(padded);

    CHECK(jetkvm_oidc_parse_discovery(
              PROVIDER_DISCOVERY, strlen(PROVIDER_DISCOVERY), PROVIDER_ISSUER,
              jwks_uri, sizeof(jwks_uri)) == JETKVM_OIDC_OK);
    CHECK(strcmp(jwks_uri, PROVIDER_JWKS_URL) == 0);
}

static void test_issuer_argument_must_be_an_http_url(void)
{
    static const char *const refused[] = {
        "accounts.google.com", "ftp://issuer.example", "https://",
        "javascript:alert(1)", "://issuer", "https:///path",
        "https://issuer.example/with space",
    };
    fake_jwks_t fake = { .jwks = OIDC_FIXTURE_JWKS, .max_age_s = 3600U };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];
    char *token = make_standard_token(OIDC_FIXTURE_KID,
                                      valid_string_audience_claims);
    for (size_t i = 0U; i < sizeof(refused) / sizeof(*refused); ++i) {
        CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, token,
                            refused[i], SESSION_IDENTITY, 0U, identity) ==
              JETKVM_OIDC_INVALID_ARGUMENT);
    }
    CHECK(fake.fetch_count == 0U);
    free(token);
}

static void test_keys_are_not_shared_between_issuers(void)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .discovery = PROVIDER_DISCOVERY,
        .max_age_s = 3600U,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];
    char *google = make_standard_token(OIDC_FIXTURE_KID,
                                       valid_string_audience_claims);
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, google, "",
                        SESSION_IDENTITY, 0U, identity) == JETKVM_OIDC_OK);
    CHECK(fake.fetch_count == 1U);

    fake.fetch_status = JETKVM_OIDC_JWKS_UNAVAILABLE;
    char *login = provider_token(PROVIDER_ISSUER, "\"cloud-client\"",
                                 "user-1");
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, login,
                        PROVIDER_ISSUER, "cloud-client:user-1", 1000U,
                        identity) == JETKVM_OIDC_JWKS_UNAVAILABLE);
    CHECK(fake.fetch_count == 2U);
    CHECK(strcmp(fake.urls[1], PROVIDER_DISCOVERY_URL) == 0);
    free(login);
    free(google);
}

static void test_other_issuer_keys_last_one_refresh_interval(void)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .discovery = PROVIDER_DISCOVERY,
        .max_age_s = 0U,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];
    char *login = provider_token(PROVIDER_ISSUER, "\"cloud-client\"",
                                 "user-1");
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, login,
                        PROVIDER_ISSUER, "cloud-client:user-1", 0U,
                        identity) == JETKVM_OIDC_OK);
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, login,
                        PROVIDER_ISSUER, "cloud-client:user-1", 10000U,
                        identity) == JETKVM_OIDC_OK);
    CHECK(fake.fetch_count == 2U);
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, login,
                        PROVIDER_ISSUER, "cloud-client:user-1", 30000U,
                        identity) == JETKVM_OIDC_OK);
    CHECK(fake.fetch_count == 3U);
    CHECK(strcmp(fake.urls[2], PROVIDER_JWKS_URL) == 0);

    fake.jwks = NULL;
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, login,
                        PROVIDER_ISSUER, "cloud-client:user-1", 60000U,
                        identity) == JETKVM_OIDC_JWKS_UNAVAILABLE);
    CHECK(fake.fetch_count == 4U);
    fake.jwks = OIDC_FIXTURE_JWKS;
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, login,
                        PROVIDER_ISSUER, "cloud-client:user-1", 90000U,
                        identity) == JETKVM_OIDC_OK);
    CHECK(fake.fetch_count == 6U);
    CHECK(strcmp(fake.urls[4], PROVIDER_DISCOVERY_URL) == 0);
    CHECK(strcmp(fake.urls[5], PROVIDER_JWKS_URL) == 0);
    free(login);
}

static void test_session_identity_cases(void)
{
    fake_jwks_t fake = {
        .jwks = OIDC_FIXTURE_JWKS,
        .discovery = PROVIDER_DISCOVERY,
        .max_age_s = 3600U,
    };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];

    char *adoption = provider_token(
        PROVIDER_ISSUER, "[\"account\",\"cloud-client\"]", "user-1");
    CHECK(validate_with(&validator, JETKVM_OIDC_REGISTRATION, adoption,
                        PROVIDER_ISSUER, "cloud-client", 0U, identity) ==
          JETKVM_OIDC_OK);
    CHECK(strcmp(identity, "cloud-client:user-1") == 0);

    struct {
        const char *audience;
        const char *subject;
        const char *saved;
        jetkvm_oidc_status_t expected;
    } cases[] = {
        { "[\"cloud-client\",\"account\"]", "user-1", "cloud-client:user-1",
          JETKVM_OIDC_OK },
        { "[\"account\",\"other-client\"]", "user-1", "cloud-client:user-1",
          JETKVM_OIDC_IDENTITY_MISMATCH },
        { "\"cloud-client\"", "user-2", "cloud-client:user-1",
          JETKVM_OIDC_IDENTITY_MISMATCH },
        { "\"cloud-client\"", "user-1", "cloud-client:user-1x",
          JETKVM_OIDC_IDENTITY_MISMATCH },
        { "\"cloud-client\"", "user-1", "cloud-client",
          JETKVM_OIDC_IDENTITY_MISMATCH },
        { "\"cloud-client\"", "user-1", "", JETKVM_OIDC_IDENTITY_MISMATCH },
        { "\"urn:jetkvm\"", "user-1", "urn:jetkvm:user-1", JETKVM_OIDC_OK },
        { "[\"account\",\"urn:jetkvm\"]", "user-1", "urn:jetkvm:user-1",
          JETKVM_OIDC_OK },
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(*cases); ++i) {
        char *token = provider_token(PROVIDER_ISSUER, cases[i].audience,
                                     cases[i].subject);
        memset(identity, 0xa5, sizeof(identity));
        CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, token,
                            PROVIDER_ISSUER, cases[i].saved, 1000U,
                            identity) == cases[i].expected);
        CHECK(cases[i].expected == JETKVM_OIDC_OK
                  ? strcmp(identity, cases[i].saved) == 0
                  : identity[0] == '\0');
        free(token);
    }

    char *colon = provider_token(PROVIDER_ISSUER, "\"urn:jetkvm\"", "user-1");
    CHECK(validate_with(&validator, JETKVM_OIDC_REGISTRATION, colon,
                        PROVIDER_ISSUER, "urn:jetkvm", 2000U, identity) ==
          JETKVM_OIDC_OK);
    CHECK(strcmp(identity, "urn:jetkvm:user-1") == 0);
    free(colon);

    char *no_audience = make_standard_token(
        OIDC_FIXTURE_KID,
        "{\"iss\":\"" PROVIDER_ISSUER "\",\"sub\":\"user-1\","
        "\"iat\":1699999900,\"exp\":1700003600}");
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, no_audience,
                        PROVIDER_ISSUER, "cloud-client:user-1", 3000U,
                        identity) == JETKVM_OIDC_MISSING_CLAIM);
    char *empty_audience = provider_token(PROVIDER_ISSUER, "[]", "user-1");
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, empty_audience,
                        PROVIDER_ISSUER, "cloud-client:user-1", 3000U,
                        identity) == JETKVM_OIDC_MISSING_CLAIM);
    CHECK(fake.fetch_count == 2U);
    free(empty_audience);
    free(no_audience);
    free(adoption);
}

static void test_identity_saved_by_older_firmware_still_logs_in(void)
{
    fake_jwks_t fake = { .jwks = OIDC_FIXTURE_JWKS, .max_age_s = 3600U };
    jetkvm_oidc_core_validator_t validator;
    init_validator(&validator, &fake);
    char identity[JETKVM_OIDC_IDENTITY_CAPACITY];
    char *token = make_standard_token(OIDC_FIXTURE_KID,
                                      valid_string_audience_claims);
    CHECK(validate_with(&validator, JETKVM_OIDC_SESSION, token, "",
                        "primary-client:subject-123", 0U, identity) ==
          JETKVM_OIDC_OK);
    free(token);
}

int main(void)
{
    test_upstream_registration_and_session_semantics();
    test_claim_validation();
    test_json_prescan_rejects_hostile_inputs();
    test_signature_and_header_rejection();
    test_jwks_validation_and_cache_headers();
    test_cache_and_kid_rotation();
    test_expired_cache_is_not_used_stale();
    test_other_issuer_from_discovery_to_session();
    test_google_makes_no_discovery_request();
    test_discovery_that_names_another_issuer_is_refused();
    test_discovery_documents_are_checked_strictly();
    test_issuer_argument_must_be_an_http_url();
    test_keys_are_not_shared_between_issuers();
    test_other_issuer_keys_last_one_refresh_interval();
    test_session_identity_cases();
    test_identity_saved_by_older_firmware_still_logs_in();
    puts("jetkvm_oidc host tests: PASS");
    return 0;
}
