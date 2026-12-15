#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "jetkvm_cloud_adoption.h"

#define LENGTH JETKVM_CLOUD_ADOPTION_CODE_LENGTH
#define TEN_MINUTES_US 600000000LL

static const int64_t s_start_us = 7000000;

static void start(jetkvm_cloud_adoption_code_t *adoption, uint8_t first,
                  int64_t now_us, char code[LENGTH + 1U])
{
    uint8_t random[JETKVM_CLOUD_ADOPTION_CODE_BYTES];
    for (size_t i = 0U; i < sizeof(random); ++i) {
        random[i] = (uint8_t)(first + i);
    }
    memset(code, 'x', LENGTH + 1U);
    jetkvm_cloud_adoption_code_start(adoption, random, now_us, code);
}

static void test_code_is_the_random_bytes_in_hex(void)
{
    jetkvm_cloud_adoption_code_t adoption = { 0 };
    char code[LENGTH + 1U];
    start(&adoption, 0xf0U, s_start_us, code);
    assert(strcmp(code,
                  "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff"
                  "000102030405060708090a0b0c0d0e0f") == 0);
}

static void test_code_works_once(void)
{
    jetkvm_cloud_adoption_code_t adoption = { 0 };
    char code[LENGTH + 1U];
    start(&adoption, 1U, s_start_us, code);
    assert(jetkvm_cloud_adoption_code_consume(&adoption, code, s_start_us));
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, code, s_start_us));
}

static void test_no_code(void)
{
    jetkvm_cloud_adoption_code_t adoption = { 0 };
    char code[LENGTH + 1U];
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, "", s_start_us));
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, NULL, s_start_us));
    start(&adoption, 2U, s_start_us, code);
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, "", s_start_us));
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, NULL, s_start_us));
    assert(jetkvm_cloud_adoption_code_consume(&adoption, code, s_start_us));
}

static void test_no_code_started(void)
{
    jetkvm_cloud_adoption_code_t adoption = { 0 };
    char zeros[LENGTH + 1U];
    memset(zeros, '0', LENGTH);
    zeros[LENGTH] = '\0';
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, zeros, s_start_us));
}

static void test_wrong_code_keeps_the_right_one(void)
{
    jetkvm_cloud_adoption_code_t adoption = { 0 };
    char code[LENGTH + 1U];
    char wrong[LENGTH + 2U];
    start(&adoption, 3U, s_start_us, code);

    memcpy(wrong, code, sizeof(code));
    wrong[LENGTH - 1U] = wrong[LENGTH - 1U] == '0' ? '1' : '0';
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, wrong, s_start_us));
    memcpy(wrong, code, sizeof(code));
    wrong[LENGTH - 1U] = '\0';
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, wrong, s_start_us));
    snprintf(wrong, sizeof(wrong), "%s0", code);
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, wrong, s_start_us));
    for (size_t i = 0U; i < LENGTH; ++i) {
        wrong[i] = (char)(code[i] >= 'a' ? code[i] - 'a' + 'A' : code[i]);
    }
    wrong[LENGTH] = '\0';
    assert(strcmp(wrong, code) != 0);
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, wrong, s_start_us));

    assert(jetkvm_cloud_adoption_code_consume(&adoption, code, s_start_us));
}

static void test_code_expires_after_ten_minutes(void)
{
    jetkvm_cloud_adoption_code_t adoption = { 0 };
    char code[LENGTH + 1U];
    start(&adoption, 4U, s_start_us, code);
    assert(jetkvm_cloud_adoption_code_consume(&adoption, code,
                                              s_start_us + TEN_MINUTES_US - 1));

    start(&adoption, 5U, s_start_us, code);
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, code,
                                               s_start_us + TEN_MINUTES_US));
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, code, s_start_us));
}

static void test_new_code_replaces_the_old_one(void)
{
    jetkvm_cloud_adoption_code_t adoption = { 0 };
    char first[LENGTH + 1U];
    char second[LENGTH + 1U];
    start(&adoption, 6U, s_start_us, first);
    start(&adoption, 7U, s_start_us + 1000, second);
    assert(strcmp(first, second) != 0);
    assert(!jetkvm_cloud_adoption_code_consume(&adoption, first,
                                               s_start_us + 1000));
    assert(jetkvm_cloud_adoption_code_consume(&adoption, second,
                                              s_start_us + TEN_MINUTES_US + 999));
}

int main(void)
{
    test_code_is_the_random_bytes_in_hex();
    test_code_works_once();
    test_no_code();
    test_no_code_started();
    test_wrong_code_keeps_the_right_one();
    test_code_expires_after_ten_minutes();
    test_new_code_replaces_the_old_one();
    puts("cloud adoption code host tests: OK");
    return 0;
}
