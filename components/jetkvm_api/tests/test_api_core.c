#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "jetkvm_api_core.h"
#include "jetkvm_api_actions.h"

static const int64_t NOW = 1800000000;

static const uint8_t ID_A[JETKVM_API_TOKEN_ID_BYTES] = {
    0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
};
static const uint8_t ID_B[JETKVM_API_TOKEN_ID_BYTES] = { 0x10 };

static void hash_of(uint8_t fill, uint8_t hash[JETKVM_API_HASH_BYTES])
{
    memset(hash, fill, JETKVM_API_HASH_BYTES);
}

static void test_bearer_header(void)
{
    const char *secret = NULL;
    size_t length = 0U;
    assert(jetkvm_api_bearer_secret("Bearer jk_abc", &secret, &length));
    assert(length == 6U && memcmp(secret, "jk_abc", 6U) == 0);
    assert(jetkvm_api_bearer_secret("bEARER   jk_abc  ", &secret, &length));
    assert(length == 6U && memcmp(secret, "jk_abc", 6U) == 0);
    assert(!jetkvm_api_bearer_secret(NULL, &secret, &length));
    assert(!jetkvm_api_bearer_secret("", &secret, &length));
    assert(!jetkvm_api_bearer_secret("Bearer", &secret, &length));
    assert(!jetkvm_api_bearer_secret("Bearer   ", &secret, &length));
    assert(!jetkvm_api_bearer_secret("Bearerjk_abc", &secret, &length));
    assert(!jetkvm_api_bearer_secret("Basic jk_abc", &secret, &length));
}

static void test_secret_text(void)
{
    uint8_t secret[JETKVM_API_TOKEN_SECRET_BYTES];
    for (size_t i = 0U; i < sizeof(secret); ++i) {
        secret[i] = (uint8_t)(0xf0U + i);
    }
    char text[JETKVM_API_TOKEN_SECRET_CAPACITY];
    jetkvm_api_secret_text(secret, text);
    assert(strcmp(text,
                  "jk_f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff0001020304050607") == 0);
}

static void test_tokens(void)
{
    jetkvm_api_tokens_t tokens = { 0 };
    uint8_t hash_a[JETKVM_API_HASH_BYTES];
    uint8_t hash_b[JETKVM_API_HASH_BYTES];
    uint8_t other[JETKVM_API_HASH_BYTES];
    hash_of(0xaa, hash_a);
    hash_of(0xbb, hash_b);
    hash_of(0xaa, other);
    other[JETKVM_API_HASH_BYTES - 1U] = 0xab;

    assert(jetkvm_api_tokens_add(&tokens, "  Build agent \n", "control",
                                 "claude-code", 0, false, 0, ID_A,
                                 hash_a) == NULL);
    assert(tokens.count == 1U);
    assert(strcmp(tokens.tokens[0].name, "Build agent") == 0);
    assert(strcmp(tokens.tokens[0].id, "0123456789abcdef") == 0);
    assert(tokens.tokens[0].role == JETKVM_API_ROLE_CONTROL);
    assert(tokens.tokens[0].expires_at == 0);

    assert(jetkvm_api_tokens_add(&tokens, "Month", "view", "", 30, true, NOW,
                                 ID_B, hash_b) == NULL);
    assert(tokens.tokens[1].expires_at == NOW + 30 * 86400);
    assert(jetkvm_api_tokens_valid(&tokens));

    assert(jetkvm_api_tokens_find_hash(&tokens, hash_a) == 0);
    assert(jetkvm_api_tokens_find_hash(&tokens, hash_b) == 1);
    assert(jetkvm_api_tokens_find_hash(&tokens, other) == -1);

    assert(jetkvm_api_tokens_add(&tokens, "   ", "view", "", 0, true, NOW,
                                 ID_B, hash_b) != NULL);
    char long_name[JETKVM_API_TOKEN_NAME_MAX + 2U];
    memset(long_name, 'n', sizeof(long_name) - 1U);
    long_name[sizeof(long_name) - 1U] = '\0';
    assert(jetkvm_api_tokens_add(&tokens, long_name, "view", "", 0, true, NOW,
                                 ID_B, hash_b) != NULL);
    assert(jetkvm_api_tokens_add(&tokens, "n", "view", long_name, 0, true,
                                 NOW, ID_B, hash_b) != NULL);
    assert(jetkvm_api_tokens_add(&tokens, "a\tb", "view", "", 0, true, NOW,
                                 ID_B, hash_b) != NULL);
    assert(jetkvm_api_tokens_add(&tokens, "n", "view", "a\x7f", 0, true, NOW,
                                 ID_B, hash_b) != NULL);
    assert(jetkvm_api_tokens_add(&tokens, "n", "webui", "", 0, true, NOW,
                                 ID_B, hash_b) != NULL);
    assert(jetkvm_api_tokens_add(&tokens, "n", "root", "", 0, true, NOW, ID_B,
                                 hash_b) != NULL);
    assert(jetkvm_api_tokens_add(&tokens, "n", "view", "", -1, true, NOW,
                                 ID_B, hash_b) != NULL);
    assert(jetkvm_api_tokens_add(&tokens, "n", "view", "", 3651, true, NOW,
                                 ID_B, hash_b) != NULL);
    assert(jetkvm_api_tokens_add(&tokens, "n", "view", "", 1, false, 0, ID_B,
                                 hash_b) != NULL);
    assert(tokens.count == 2U);

    assert(!jetkvm_api_tokens_remove(&tokens, "ffffffffffffffff"));
    assert(jetkvm_api_tokens_remove(&tokens, "0123456789abcdef"));
    assert(tokens.count == 1U);
    assert(strcmp(tokens.tokens[0].name, "Month") == 0);
    assert(jetkvm_api_tokens_find_hash(&tokens, hash_a) == -1);
    assert(jetkvm_api_tokens_find_hash(&tokens, hash_b) == 0);

    while (tokens.count < JETKVM_API_TOKEN_MAX) {
        assert(jetkvm_api_tokens_add(&tokens, "fill", "admin", "", 0, false,
                                     0, ID_A, hash_a) == NULL);
    }
    assert(jetkvm_api_tokens_add(&tokens, "one more", "admin", "", 0, false,
                                 0, ID_A, hash_a) != NULL);
    assert(tokens.count == JETKVM_API_TOKEN_MAX);
}

static void test_stored_tokens_are_checked(void)
{
    jetkvm_api_tokens_t tokens = { 0 };
    uint8_t hash[JETKVM_API_HASH_BYTES];
    hash_of(1, hash);
    assert(jetkvm_api_tokens_add(&tokens, "ok", "view", "", 0, false, 0, ID_A,
                                 hash) == NULL);
    jetkvm_api_tokens_t damaged = tokens;
    damaged.count = JETKVM_API_TOKEN_MAX + 1U;
    assert(!jetkvm_api_tokens_valid(&damaged));
    damaged = tokens;
    memset(damaged.tokens[0].name, 'x', sizeof(damaged.tokens[0].name));
    assert(!jetkvm_api_tokens_valid(&damaged));
    damaged = tokens;
    damaged.tokens[0].role = JETKVM_API_ROLE_WEB_UI;
    assert(!jetkvm_api_tokens_valid(&damaged));
    damaged = tokens;
    damaged.tokens[0].id[4] = '\0';
    assert(!jetkvm_api_tokens_valid(&damaged));
}

static void test_expiry(void)
{
    jetkvm_api_token_t token = { .name = "Month", .expires_at = NOW };
    jetkvm_api_error_t error = { 0 };
    assert(!jetkvm_api_token_expired(&token, true, NOW - 1, &error));
    assert(error.status == 0);
    assert(jetkvm_api_token_expired(&token, true, NOW, &error));
    assert(error.status == 401 && error.code == -32001);
    assert(strstr(error.message, "\"Month\" expired on 2027-01-15") != NULL);
    memset(&error, 0, sizeof(error));
    assert(jetkvm_api_token_expired(&token, false, 0, &error));
    assert(error.status == 401 && strstr(error.message, "no time") != NULL);
    token.expires_at = 0;
    assert(!jetkvm_api_token_expired(&token, false, 0, &error));
    assert(!jetkvm_api_token_expired(&token, true, NOW, &error));
}

static void test_time_text(void)
{
    char text[JETKVM_API_TIME_CAPACITY];
    jetkvm_api_time_text(NOW, text);
    assert(strcmp(text, "2027-01-15T08:00:00Z") == 0);
}

static bool refused(jetkvm_api_role_t role, const char *method,
                    jetkvm_api_error_t *error)
{
    jetkvm_api_identity_t identity = { .name = "T", .role = role };
    memset(error, 0, sizeof(*error));
    return jetkvm_api_method_refused(&identity, method, error);
}

static void test_method_roles(void)
{
    jetkvm_api_error_t error;
    assert(!refused(JETKVM_API_ROLE_VIEW, "getVideoState", &error));
    assert(refused(JETKVM_API_ROLE_VIEW, "absMouseReport", &error));
    assert(error.status == 403 && error.code == -32002);
    assert(strcmp(error.message,
                  "The method absMouseReport needs the control role. The "
                  "token \"T\" has the view role.") == 0);
    assert(!refused(JETKVM_API_ROLE_CONTROL, "absMouseReport", &error));
    assert(!refused(JETKVM_API_ROLE_CONTROL, "getVideoState", &error));
    assert(!refused(JETKVM_API_ROLE_CONTROL, "mountWithHTTP", &error));
    assert(refused(JETKVM_API_ROLE_CONTROL, "setNetworkSettings", &error));
    assert(!refused(JETKVM_API_ROLE_ADMIN, "setNetworkSettings", &error));
    assert(!refused(JETKVM_API_ROLE_ADMIN, "factoryReset", &error));
    assert(refused(JETKVM_API_ROLE_ADMIN, "createApiToken", &error));
    assert(strcmp(error.message, "The method createApiToken works only in "
                                 "the JetKVM web UI.") == 0);
    assert(refused(JETKVM_API_ROLE_ADMIN, "setPersonControl", &error));
    assert(refused(JETKVM_API_ROLE_ADMIN, "setApiAccessEnabled", &error));
    assert(refused(JETKVM_API_ROLE_ADMIN, "revokeApiToken", &error));
    assert(refused(JETKVM_API_ROLE_ADMIN, "getApiAccess", &error));
    assert(refused(JETKVM_API_ROLE_ADMIN, "setUsbDebuggingState", &error));
    assert(refused(JETKVM_API_ROLE_ADMIN, "startCloudAdoption", &error));
    assert(refused(JETKVM_API_ROLE_ADMIN, "getLocalAccess", &error));
    assert(refused(JETKVM_API_ROLE_ADMIN, "setLocalAccess", &error));
    assert(!refused(JETKVM_API_ROLE_ADMIN, "getUsbDebuggingState", &error));
    assert(refused(JETKVM_API_ROLE_NONE, "ping", &error));
    assert(refused(JETKVM_API_ROLE_WEB_UI, "ping", &error));

    assert(jetkvm_api_method_is_input("wheelReport"));
    assert(jetkvm_api_method_is_input("runKeyboardMacro"));
    assert(refused(JETKVM_API_ROLE_VIEW, "runKeyboardMacro", &error));
    assert(!refused(JETKVM_API_ROLE_CONTROL, "runKeyboardMacro", &error));
    assert(jetkvm_api_method_is_input("runActions"));
    assert(refused(JETKVM_API_ROLE_VIEW, "runActions", &error));
    assert(!refused(JETKVM_API_ROLE_CONTROL, "runActions", &error));
    assert(jetkvm_api_method_is_input("keypressReport"));
    assert(!jetkvm_api_method_is_input("wakeHost"));
    assert(jetkvm_api_role_parse("webui") == JETKVM_API_ROLE_NONE);
    assert(jetkvm_api_role_parse("Admin") == JETKVM_API_ROLE_NONE);
    assert(jetkvm_api_role_parse("admin") == JETKVM_API_ROLE_ADMIN);
}

static void test_person_input_hold(void)
{
    const int64_t second = 1000000;
    jetkvm_api_person_input_t input = { 0 };
    assert(!jetkvm_api_person_input_holds(&input, 0));
    jetkvm_api_person_input_note(&input, true, 10 * second);
    assert(!jetkvm_api_person_input_holds(&input, 10 * second));
    jetkvm_api_person_input_note(&input, false, 20 * second);
    assert(jetkvm_api_person_input_holds(&input, 20 * second));
    assert(jetkvm_api_person_input_holds(&input, 25 * second - 1));
    assert(!jetkvm_api_person_input_holds(&input, 25 * second));
    jetkvm_api_person_input_note(&input, true, 24 * second);
    assert(jetkvm_api_person_input_holds(&input, 28 * second));
    assert(!jetkvm_api_person_input_holds(&input, 29 * second));
    jetkvm_api_person_input_note(&input, true, 40 * second);
    assert(!jetkvm_api_person_input_holds(&input, 40 * second));
}

static void test_screen_points(void)
{
    const jetkvm_api_screen_t screen = {
        .source_width = 1920, .source_height = 1080,
        .shown_width = 1920, .shown_height = 1080,
        .view_width = 1280, .view_height = 720,
    };
    jetkvm_api_point_t point;
    assert(jetkvm_api_screen_point(&screen, 0, 0, &point));
    assert(point.hid_x == 12 && point.hid_y == 22);
    assert(point.screen_x == 0 && point.screen_y == 0);
    assert(jetkvm_api_screen_point(&screen, 1279, 719, &point));
    assert(point.hid_x == 32754 && point.hid_y == 32744);
    assert(point.screen_x == 1919 && point.screen_y == 1079);
    assert(jetkvm_api_screen_point(&screen, 640, 360, &point));
    assert(point.screen_x == 960 && point.screen_y == 540);
    assert(point.pointer_x_ppm == 500390 && point.pointer_y_ppm == 500694);
    assert(!jetkvm_api_screen_point(&screen, 1280, 0, &point));
    assert(!jetkvm_api_screen_point(&screen, 0, 720, &point));
    assert(!jetkvm_api_screen_point(&screen, -1, 0, &point));
    const jetkvm_api_screen_t none = { 0 };
    assert(!jetkvm_api_screen_point(&none, 0, 0, &point));

    /* The screenshot of the Mini lacks the last 8 lines of a 1080-line
     * screen: its last line is line 1071 of the screen, not line 1079. */
    const jetkvm_api_screen_t cropped = {
        .source_width = 1920, .source_height = 1080,
        .shown_width = 1920, .shown_height = 1072,
        .view_width = 1200, .view_height = 670,
    };
    assert(jetkvm_api_screen_point(&cropped, 1199, 669, &point));
    assert(point.screen_x == 1919 && point.screen_y == 1071);
    assert(point.hid_x == 32753 && point.hid_y == 32500);
}

static void test_screen_regions(void)
{
    const jetkvm_api_screen_t screen = {
        .source_width = 1920, .source_height = 1080,
        .shown_width = 1920, .shown_height = 1080,
        .view_width = 1280, .view_height = 720,
    };
    jetkvm_api_region_t source;
    jetkvm_api_region_t view = { 320, 180, 640, 360 };
    assert(jetkvm_api_screen_region(&screen, &view, &source));
    assert(source.x == 480 && source.y == 270 && source.width == 960 &&
           source.height == 540);
    view = (jetkvm_api_region_t){ 1, 1, 33, 33 };
    assert(jetkvm_api_screen_region(&screen, &view, &source));
    assert(source.x == 1 && source.y == 1 && source.width == 50 &&
           source.height == 50);
    view = (jetkvm_api_region_t){ 1275, 715, 5, 5 };
    assert(jetkvm_api_screen_region(&screen, &view, &source));
    assert(source.width == 32 && source.height == 32);
    assert(source.x == 1888 && source.y == 1048);
    view = (jetkvm_api_region_t){ 0, 0, 1280, 720 };
    assert(jetkvm_api_screen_region(&screen, &view, &source));
    assert(source.x == 0 && source.y == 0 && source.width == 1920 &&
           source.height == 1080);

    const jetkvm_api_screen_t cropped = {
        .source_width = 1920, .source_height = 1080,
        .shown_width = 1920, .shown_height = 1072,
        .view_width = 1200, .view_height = 670,
    };
    view = (jetkvm_api_region_t){ 300, 335, 600, 335 };
    assert(jetkvm_api_screen_region(&cropped, &view, &source));
    assert(source.x == 480 && source.y == 536 && source.width == 960 &&
           source.height == 536);
    view = (jetkvm_api_region_t){ 1, 0, 1280, 720 };
    assert(!jetkvm_api_screen_region(&screen, &view, &source));
    view = (jetkvm_api_region_t){ 0, 0, 0, 720 };
    assert(!jetkvm_api_screen_region(&screen, &view, &source));
    view = (jetkvm_api_region_t){ -1, 0, 10, 10 };
    assert(!jetkvm_api_screen_region(&screen, &view, &source));
}

/* A zoom shows at least 32 source pixels, and moves in from the edge of the
 * screen. Its screen elements are those of the part of the screenshot that
 * its image shows. */
static void test_screen_view_area(void)
{
    const jetkvm_api_screen_t screen = {
        .source_width = 3840, .source_height = 2160,
        .shown_width = 3840, .shown_height = 2160,
        .view_width = 1280, .view_height = 720,
    };
    static const struct {
        jetkvm_api_region_t region;
        jetkvm_api_region_t area;
    } cases[] = {
        {{ 100, 100, 400, 300 }, { 100, 100, 400, 300 }},
        {{ 100, 100, 5, 5 }, { 100, 100, 11, 11 }},
        {{ 1279, 719, 1, 1 }, { 1269, 709, 11, 11 }},
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        jetkvm_api_region_t source;
        jetkvm_api_region_t area;
        assert(jetkvm_api_screen_region(&screen, &cases[i].region, &source));
        jetkvm_api_screen_view_area(&screen, &source, &area);
        assert(area.x == cases[i].area.x && area.y == cases[i].area.y &&
               area.width == cases[i].area.width &&
               area.height == cases[i].area.height);
    }
}

static void test_region_text(void)
{
    jetkvm_api_region_t region;
    assert(jetkvm_api_region_parse("10,20,300,400", &region));
    assert(region.x == 10 && region.y == 20 && region.width == 300 &&
           region.height == 400);
    assert(jetkvm_api_region_parse(" 1 , 2 ,3, 4 ", &region));
    assert(region.x == 1 && region.height == 4);
    assert(!jetkvm_api_region_parse("1,2,3", &region));
    assert(!jetkvm_api_region_parse("1,2,3,4,5", &region));
    assert(!jetkvm_api_region_parse("1,2,x,4", &region));
    assert(!jetkvm_api_region_parse("", &region));
    assert(!jetkvm_api_region_parse("1,2,3,4px", &region));
}

static void test_screenshot_params(void)
{
    bool full = true;
    assert(jetkvm_api_screenshot_size_parse(NULL, &full) && !full);
    full = true;
    assert(jetkvm_api_screenshot_size_parse("", &full) && !full);
    assert(jetkvm_api_screenshot_size_parse("full", &full) && full);
    assert(!jetkvm_api_screenshot_size_parse("FULL", &full));
    assert(!jetkvm_api_screenshot_size_parse("default", &full));
    assert(!jetkvm_api_screenshot_size_parse("full ", &full));
    assert(!jetkvm_api_screenshot_size_parse(" full", &full));
    assert(!jetkvm_api_screenshot_size_parse("half", &full));

    uint8_t quality = 99U;
    assert(jetkvm_api_screenshot_quality_parse(NULL, &quality) &&
           quality == 0U);
    quality = 99U;
    assert(jetkvm_api_screenshot_quality_parse("", &quality) && quality == 0U);
    assert(jetkvm_api_screenshot_quality_parse("1", &quality) && quality == 1U);
    assert(jetkvm_api_screenshot_quality_parse("50", &quality) &&
           quality == 50U);
    assert(jetkvm_api_screenshot_quality_parse("80", &quality) &&
           quality == 80U);
    assert(jetkvm_api_screenshot_quality_parse("100", &quality) &&
           quality == 100U);
    assert(!jetkvm_api_screenshot_quality_parse("0", &quality));
    assert(!jetkvm_api_screenshot_quality_parse("101", &quality));
    assert(!jetkvm_api_screenshot_quality_parse("-1", &quality));
    assert(!jetkvm_api_screenshot_quality_parse("+80", &quality));
    assert(!jetkvm_api_screenshot_quality_parse(" 80", &quality));
    assert(!jetkvm_api_screenshot_quality_parse("80 ", &quality));
    assert(!jetkvm_api_screenshot_quality_parse("80.0", &quality));
    assert(!jetkvm_api_screenshot_quality_parse("80px", &quality));
    assert(!jetkvm_api_screenshot_quality_parse("abc", &quality));
    assert(!jetkvm_api_screenshot_quality_parse("999999999999999999999",
                                                &quality));
}

static void test_wait_params(void)
{
    jetkvm_api_wait_mode_t mode = JETKVM_API_WAIT_CHANGE;
    assert(jetkvm_api_wait_mode_parse(NULL, false, &mode) &&
           mode == JETKVM_API_WAIT_NONE);
    mode = JETKVM_API_WAIT_STABLE;
    assert(jetkvm_api_wait_mode_parse("", false, &mode) &&
           mode == JETKVM_API_WAIT_NONE);
    assert(jetkvm_api_wait_mode_parse("change", false, &mode) &&
           mode == JETKVM_API_WAIT_CHANGE);
    assert(jetkvm_api_wait_mode_parse("stable", false, &mode) &&
           mode == JETKVM_API_WAIT_STABLE);
    assert(!jetkvm_api_wait_mode_parse("none", false, &mode));
    assert(jetkvm_api_wait_mode_parse("none", true, &mode) &&
           mode == JETKVM_API_WAIT_NONE);
    assert(!jetkvm_api_wait_mode_parse("Change", true, &mode));
    assert(!jetkvm_api_wait_mode_parse("STABLE", true, &mode));
    assert(!jetkvm_api_wait_mode_parse(" change", true, &mode));
    assert(!jetkvm_api_wait_mode_parse("change ", true, &mode));
    assert(!jetkvm_api_wait_mode_parse("other", true, &mode));

    uint32_t value = 0U;
    assert(jetkvm_api_uint_range_parse(NULL, 0U, 30000U, 5000U, &value) &&
           value == 5000U);
    assert(jetkvm_api_uint_range_parse("", 0U, 30000U, 300U, &value) &&
           value == 300U);
    assert(jetkvm_api_uint_range_parse("0", 0U, 30000U, 5000U, &value) &&
           value == 0U);
    assert(jetkvm_api_uint_range_parse("30000", 0U, 30000U, 5000U, &value) &&
           value == 30000U);
    assert(jetkvm_api_uint_range_parse("1234", 10U, 30000U, 5000U, &value) &&
           value == 1234U);
    assert(!jetkvm_api_uint_range_parse("9", 10U, 30000U, 5000U, &value));
    assert(!jetkvm_api_uint_range_parse("30001", 0U, 30000U, 5000U, &value));
    assert(!jetkvm_api_uint_range_parse("-1", 0U, 30000U, 5000U, &value));
    assert(!jetkvm_api_uint_range_parse("+10", 0U, 30000U, 5000U, &value));
    assert(!jetkvm_api_uint_range_parse(" 10", 0U, 30000U, 5000U, &value));
    assert(!jetkvm_api_uint_range_parse("10 ", 0U, 30000U, 5000U, &value));
    assert(!jetkvm_api_uint_range_parse("10ms", 0U, 30000U, 5000U, &value));
    assert(!jetkvm_api_uint_range_parse("10.0", 0U, 30000U, 5000U, &value));
    assert(!jetkvm_api_uint_range_parse("999999999999999999999", 0U, 30000U,
                                        5000U, &value));

    uint16_t permille = 0U;
    assert(jetkvm_api_threshold_parse(NULL, &permille) &&
           permille == JETKVM_API_WAIT_THRESHOLD_DEFAULT_PERMILLE);
    assert(jetkvm_api_threshold_parse("", &permille) &&
           permille == JETKVM_API_WAIT_THRESHOLD_DEFAULT_PERMILLE);
    assert(jetkvm_api_threshold_parse("0", &permille) && permille == 0U);
    assert(jetkvm_api_threshold_parse("0.0", &permille) && permille == 0U);
    assert(jetkvm_api_threshold_parse("0.04", &permille) && permille == 0U);
    assert(jetkvm_api_threshold_parse("0.05", &permille) && permille == 1U);
    assert(jetkvm_api_threshold_parse("0.5", &permille) && permille == 5U);
    assert(jetkvm_api_threshold_parse("1", &permille) && permille == 10U);
    assert(jetkvm_api_threshold_parse("1.0", &permille) && permille == 10U);
    assert(jetkvm_api_threshold_parse("2.5", &permille) && permille == 25U);
    assert(jetkvm_api_threshold_parse("12.34", &permille) && permille == 123U);
    assert(jetkvm_api_threshold_parse("12.35", &permille) && permille == 124U);
    assert(jetkvm_api_threshold_parse("99.95", &permille) &&
           permille == 1000U);
    assert(jetkvm_api_threshold_parse("100", &permille) && permille == 1000U);
    assert(jetkvm_api_threshold_parse("100.000", &permille) &&
           permille == 1000U);
    assert(!jetkvm_api_threshold_parse("100.01", &permille));
    assert(!jetkvm_api_threshold_parse("100.1", &permille));
    assert(!jetkvm_api_threshold_parse("101", &permille));
    assert(!jetkvm_api_threshold_parse("-1", &permille));
    assert(!jetkvm_api_threshold_parse("+1", &permille));
    assert(!jetkvm_api_threshold_parse(".5", &permille));
    assert(!jetkvm_api_threshold_parse("1.", &permille));
    assert(!jetkvm_api_threshold_parse("1..0", &permille));
    assert(!jetkvm_api_threshold_parse(" 1", &permille));
    assert(!jetkvm_api_threshold_parse("1 ", &permille));
    assert(!jetkvm_api_threshold_parse("NaN", &permille));
    assert(!jetkvm_api_threshold_parse("inf", &permille));
    assert(!jetkvm_api_threshold_parse("1e2", &permille));
    assert(!jetkvm_api_threshold_parse("abc", &permille));
    assert(!jetkvm_api_threshold_parse("999999999999999999999", &permille));

    assert(jetkvm_api_threshold_from_double(0.0, &permille) && permille == 0U);
    assert(jetkvm_api_threshold_from_double(0.05, &permille) && permille == 1U);
    assert(jetkvm_api_threshold_from_double(0.5, &permille) && permille == 5U);
    assert(jetkvm_api_threshold_from_double(1.0, &permille) && permille == 10U);
    assert(jetkvm_api_threshold_from_double(2.5, &permille) && permille == 25U);
    assert(jetkvm_api_threshold_from_double(100.0, &permille) &&
           permille == 1000U);
    assert(!jetkvm_api_threshold_from_double(-0.01, &permille));
    assert(!jetkvm_api_threshold_from_double(-1.0, &permille));
    assert(!jetkvm_api_threshold_from_double(100.01, &permille));
    assert(!jetkvm_api_threshold_from_double(101.0, &permille));
    assert(!jetkvm_api_threshold_from_double((double)NAN, &permille));
    assert(!jetkvm_api_threshold_from_double((double)INFINITY, &permille));
    assert(!jetkvm_api_threshold_from_double(-(double)INFINITY, &permille));
}

static bool key_usage(const char *name, uint8_t *usage)
{
    static const struct { const char *name; uint8_t usage; } keys[] = {
        { "KeyC", 0x06 }, { "Delete", 0x4c }, { "Enter", 0x28 },
        { "F5", 0x3e }, { "Digit1", 0x1e }, { "Slash", 0x38 },
        { "NumpadEnter", 0x58 }, { "KeyA", 0x04 }, { "KeyB", 0x05 },
        { "KeyD", 0x07 }, { "KeyE", 0x08 }, { "KeyF", 0x09 },
        { "KeyG", 0x0a },
    };
    for (size_t i = 0U; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        if (strcmp(keys[i].name, name) == 0) {
            *usage = keys[i].usage;
            return true;
        }
    }
    return false;
}

static bool combination(const char *text, uint8_t *modifier, uint8_t keys[6])
{
    char reason[96];
    return jetkvm_api_key_combination(text, key_usage, modifier, keys, reason,
                                      sizeof(reason));
}

static void test_key_combinations(void)
{
    uint8_t modifier;
    uint8_t keys[6];
    assert(combination("ctrl+alt+delete", &modifier, keys));
    assert(modifier == 0x05 && keys[0] == 0x4c && keys[1] == 0);
    assert(combination("Ctrl + C", &modifier, keys));
    assert(modifier == 0x01 && keys[0] == 0x06);
    assert(combination("cmd+shift+1", &modifier, keys));
    assert(modifier == 0x0a && keys[0] == 0x1e);
    assert(combination("altgr+/", &modifier, keys));
    assert(modifier == 0x40 && keys[0] == 0x38);
    assert(combination("f5", &modifier, keys));
    assert(modifier == 0 && keys[0] == 0x3e);
    assert(combination("return", &modifier, keys) && keys[0] == 0x28);
    assert(combination("NumpadEnter", &modifier, keys) && keys[0] == 0x58);
    assert(combination("shift", &modifier, keys));
    assert(modifier == 0x02 && keys[0] == 0);
    assert(combination("a+b+c", &modifier, keys));
    assert(keys[0] == 0x04 && keys[1] == 0x05 && keys[2] == 0x06);

    char reason[96];
    assert(!jetkvm_api_key_combination("ctrl+", key_usage, &modifier, keys,
                                       reason, sizeof(reason)));
    assert(strstr(reason, "must name a key") != NULL);
    assert(!jetkvm_api_key_combination("", key_usage, &modifier, keys, reason,
                                       sizeof(reason)));
    assert(!jetkvm_api_key_combination("ctrl+hyper", key_usage, &modifier,
                                       keys, reason, sizeof(reason)));
    assert(strcmp(reason, "unknown key: hyper") == 0);
    assert(!jetkvm_api_key_combination("a+b+c+d+e+f+g", key_usage, &modifier,
                                       keys, reason, sizeof(reason)));
    assert(strstr(reason, "at most 6 keys") != NULL);
}

static bool reject_tilde_text(const char *text, size_t size, void *ctx,
                              char *reason, size_t capacity)
{
    (void)ctx;
    if (memchr(text, '~', size) != NULL) {
        snprintf(reason, capacity, "character ~ cannot be typed");
        return false;
    }
    return true;
}

static bool parse_actions_json(const char *json,
                               jetkvm_api_text_validate_fn validate,
                               jetkvm_api_action_batch_t *batch,
                               char *reason, size_t capacity)
{
    cJSON *parsed = cJSON_Parse(json);
    assert(parsed != NULL);
    bool ok = jetkvm_api_actions_parse(parsed, key_usage, validate, NULL,
                                       batch, reason, capacity);
    cJSON_Delete(parsed);
    return ok;
}

static void test_action_points(void)
{
    const jetkvm_api_screen_t cropped = {
        .source_width = 1920, .source_height = 1080,
        .shown_width = 1920, .shown_height = 1072,
        .view_width = 1200, .view_height = 670,
    };
    jetkvm_api_point_t pt;
    assert(jetkvm_api_action_point(&cropped, JETKVM_API_COORD_DEFAULT, 0, 0,
                                   1199, 669, &pt));
    assert(pt.screen_x == 1919 && pt.screen_y == 1071);
    assert(!jetkvm_api_action_point(&cropped, JETKVM_API_COORD_DEFAULT, 0, 0,
                                    1200, 0, &pt));

    assert(jetkvm_api_action_point(&cropped, JETKVM_API_COORD_FULL, 0, 0,
                                   0, 0, &pt));
    assert(pt.screen_x == 0 && pt.screen_y == 0);
    assert(jetkvm_api_action_point(&cropped, JETKVM_API_COORD_FULL, 0, 0,
                                   1919, 1079, &pt));
    assert(pt.screen_x == 1919 && pt.screen_y == 1079);
    assert(pt.hid_x == 32758 && pt.hid_y == 32751);
    assert(!jetkvm_api_action_point(&cropped, JETKVM_API_COORD_FULL, 0, 0,
                                    1920, 0, &pt));
    assert(!jetkvm_api_action_point(&cropped, JETKVM_API_COORD_FULL, 0, 0,
                                    0, 1080, &pt));

    assert(jetkvm_api_action_point(&cropped, JETKVM_API_COORD_DEFAULT, 640,
                                   360, 0, 0, &pt));
    assert(pt.screen_x == 1 && pt.screen_y == 1);
    assert(jetkvm_api_action_point(&cropped, JETKVM_API_COORD_DEFAULT, 640,
                                   360, 639, 359, &pt));
    assert(pt.screen_x == 1918 && pt.screen_y == 1078);
    assert(!jetkvm_api_action_point(&cropped, JETKVM_API_COORD_DEFAULT, 640,
                                    360, 640, 0, &pt));
    assert(!jetkvm_api_action_point(&cropped, JETKVM_API_COORD_DEFAULT, 640,
                                    0, 0, 0, &pt));
    assert(!jetkvm_api_action_point(&cropped, JETKVM_API_COORD_DEFAULT, -1,
                                    360, 0, 0, &pt));
}

static void test_key_hold(void)
{
    jetkvm_api_key_hold_t hold = { 0 };
    assert(!jetkvm_api_key_hold_active(&hold));

    const uint8_t k_a[6] = { 0x04 };
    const uint8_t k_bc[6] = { 0x05, 0x06 };
    const uint8_t k_def[6] = { 0x07, 0x08, 0x09 };
    const uint8_t k_g[6] = { 0x0a };
    assert(jetkvm_api_key_hold_down(&hold, 0x01, k_a));
    assert(hold.dirty && jetkvm_api_key_hold_active(&hold));
    assert(hold.modifier == 0x01 && hold.keys[0] == 0x04 && hold.keys[1] == 0);

    assert(jetkvm_api_key_hold_down(&hold, 0x04, k_a));
    assert(hold.modifier == 0x05 && hold.keys[0] == 0x04 && hold.keys[1] == 0);

    assert(jetkvm_api_key_hold_down(&hold, 0x00, k_bc));
    assert(jetkvm_api_key_hold_down(&hold, 0x00, k_def));
    assert(hold.keys[5] == 0x09);

    assert(!jetkvm_api_key_hold_down(&hold, 0x02, k_g));
    assert(hold.modifier == 0x05 && hold.keys[5] == 0x09);

    jetkvm_api_key_hold_up(&hold, 0x01, k_bc);
    assert(hold.modifier == 0x04);
    assert(hold.keys[0] == 0x04 && hold.keys[1] == 0x07 &&
           hold.keys[2] == 0x08 && hold.keys[3] == 0x09 &&
           hold.keys[4] == 0 && hold.keys[5] == 0);

    jetkvm_api_key_hold_clear(&hold);
    assert(!jetkvm_api_key_hold_active(&hold));
    assert(hold.modifier == 0 && hold.keys[0] == 0);
}

static void test_actions_parse(void)
{
    jetkvm_api_action_batch_t batch;
    char reason[256];

    static const char all_types[] =
        "{"
        "\"coordinate_space\":\"full\","
        "\"image_width\":1920,\"image_height\":1080,"
        "\"actions\":["
        "  {\"type\":\"type_text\",\"text\":\"hello\\n\"},"
        "  {\"type\":\"press_key\",\"keys\":\"ctrl+c\",\"repeat\":3},"
        "  {\"type\":\"key_down\",\"key\":\"alt\"},"
        "  {\"type\":\"key_down\",\"keys\":\"shift+a\"},"
        "  {\"type\":\"key_up\",\"key\":\"a\"},"
        "  {\"type\":\"key_up\",\"key\":\"all\"},"
        "  {\"type\":\"key_up\"},"
        "  {\"type\":\"click\",\"x\":100,\"y\":200,\"button\":\"right\",\"count\":2},"
        "  {\"type\":\"move_mouse\",\"x\":10,\"y\":20},"
        "  {\"type\":\"scroll\",\"x\":50,\"y\":60,\"direction\":\"down\",\"amount\":5},"
        "  {\"type\":\"wait_ms\",\"ms\":250},"
        "  {\"type\":\"wait_for_screen\",\"mode\":\"stable\",\"timeout_ms\":4000,"
        "   \"stable_ms\":400,\"threshold\":2.5,\"region\":\"0,0,100,100\","
        "   \"size\":\"full\",\"quality\":90},"
        "  {\"type\":\"screenshot\",\"region\":\"10,20,300,200\",\"size\":\"full\",\"quality\":75}"
        "]"
        "}";
    cJSON *parsed = cJSON_Parse(all_types);
    assert(parsed != NULL);
    assert(jetkvm_api_actions_parse(parsed, key_usage, reject_tilde_text, NULL,
                                    &batch, reason, sizeof(reason)));
    assert(batch.coord_space == JETKVM_API_COORD_FULL);
    assert(batch.image_width == 1920 && batch.image_height == 1080);
    assert(batch.count == 13U && batch.needs_pointer && batch.needs_screen);
    assert(batch.steps[0].type == JETKVM_API_ACTION_TYPE_TEXT &&
           batch.steps[0].data.type_text.characters == 6U);
    assert(batch.steps[1].type == JETKVM_API_ACTION_PRESS_KEY &&
           batch.steps[1].data.press_key.modifier == 0x01 &&
           batch.steps[1].data.press_key.keys[0] == 0x06 &&
           batch.steps[1].data.press_key.repeat == 3);
    assert(batch.steps[2].type == JETKVM_API_ACTION_KEY_DOWN &&
           batch.steps[2].data.key_down.modifier == 0x04);
    assert(batch.steps[3].type == JETKVM_API_ACTION_KEY_DOWN &&
           batch.steps[3].data.key_down.modifier == 0x02 &&
           batch.steps[3].data.key_down.keys[0] == 0x04);
    assert(batch.steps[4].type == JETKVM_API_ACTION_KEY_UP &&
           !batch.steps[4].data.key_up.release_all &&
           batch.steps[4].data.key_up.keys[0] == 0x04);
    assert(batch.steps[5].data.key_up.release_all);
    assert(batch.steps[6].data.key_up.release_all);
    assert(batch.steps[7].data.click.button_mask == 2U &&
           batch.steps[7].data.click.count == 2);
    assert(batch.steps[8].data.move_mouse.x == 10 &&
           batch.steps[8].data.move_mouse.y == 20);
    assert(batch.steps[9].data.scroll.wheel_y == -1 &&
           batch.steps[9].data.scroll.amount == 5);
    assert(batch.steps[10].data.wait_ms.ms == 250U);
    assert(batch.steps[11].data.wait_for_screen.mode == JETKVM_API_WAIT_STABLE &&
           batch.steps[11].data.wait_for_screen.on_timeout ==
               JETKVM_API_ON_TIMEOUT_STOP &&
           batch.steps[11].data.wait_for_screen.timeout_ms == 4000U &&
           batch.steps[11].data.wait_for_screen.stable_ms == 400U &&
           batch.steps[11].data.wait_for_screen.threshold_permille == 25U &&
           batch.steps[11].data.wait_for_screen.has_region &&
           batch.steps[11].data.wait_for_screen.full_size &&
           batch.steps[11].data.wait_for_screen.quality == 90U);
    assert(batch.steps[12].data.screenshot.has_region &&
           batch.steps[12].data.screenshot.full_size &&
           batch.steps[12].data.screenshot.quality == 75U);
    cJSON_Delete(parsed);

    assert(parse_actions_json(
        "{\"actions\":["
        "{\"type\":\"wait_for_screen\"},"
        "{\"type\":\"wait_for_screen\",\"on_timeout\":\"stop\"},"
        "{\"type\":\"wait_for_screen\",\"on_timeout\":\"continue\"}]}",
        NULL, &batch, reason, sizeof(reason)));
    assert(batch.count == 3U);
    assert(batch.steps[0].data.wait_for_screen.on_timeout ==
           JETKVM_API_ON_TIMEOUT_STOP);
    assert(batch.steps[1].data.wait_for_screen.on_timeout ==
           JETKVM_API_ON_TIMEOUT_STOP);
    assert(batch.steps[2].data.wait_for_screen.on_timeout ==
           JETKVM_API_ON_TIMEOUT_CONTINUE);

    assert(parse_actions_json(
        "{\"actions\":[{\"type\":\"press_key\",\"keys\":\"enter\"}]}",
        NULL, &batch, reason, sizeof(reason)));
    assert(!batch.needs_pointer && !batch.needs_screen &&
           batch.coord_space == JETKVM_API_COORD_DEFAULT);

    assert(!parse_actions_json("[]", NULL, &batch, reason, sizeof(reason)));
    assert(!parse_actions_json("{}", NULL, &batch, reason, sizeof(reason)));
    assert(!parse_actions_json("{\"actions\":[]}", NULL, &batch, reason,
                               sizeof(reason)));
    assert(!parse_actions_json(
        "{\"coordinate_space\":\"half\",\"actions\":[{\"type\":\"wait_ms\",\"ms\":1}]}",
        NULL, &batch, reason, sizeof(reason)));
    assert(!parse_actions_json(
        "{\"image_width\":1920,\"actions\":[{\"type\":\"wait_ms\",\"ms\":1}]}",
        NULL, &batch, reason, sizeof(reason)));
    assert(!parse_actions_json(
        "{\"image_width\":0,\"image_height\":1080,\"actions\":[{\"type\":\"wait_ms\",\"ms\":1}]}",
        NULL, &batch, reason, sizeof(reason)));
    assert(!parse_actions_json(
        "{\"image_width\":7681,\"image_height\":1080,\"actions\":[{\"type\":\"wait_ms\",\"ms\":1}]}",
        NULL, &batch, reason, sizeof(reason)));

    cJSON *too_many = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(too_many, "actions");
    for (int i = 0; i < 33; ++i) {
        cJSON *step = cJSON_CreateObject();
        cJSON_AddStringToObject(step, "type", "wait_ms");
        cJSON_AddNumberToObject(step, "ms", 1);
        cJSON_AddItemToArray(arr, step);
    }
    assert(!jetkvm_api_actions_parse(too_many, key_usage, NULL, NULL, &batch,
                                     reason, sizeof(reason)));
    cJSON_Delete(too_many);

    assert(!parse_actions_json(
        "{\"actions\":["
        "{\"type\":\"wait_ms\",\"ms\":10},"
        "{\"type\":\"press_key\",\"keys\":\"enter\"},"
        "{\"type\":\"type_text\",\"text\":\"bad~char\"}]}",
        reject_tilde_text, &batch, reason, sizeof(reason)));
    assert(strstr(reason, "step 3:") != NULL);

    cJSON *bad_utf8 = cJSON_CreateObject();
    cJSON *u_arr = cJSON_AddArrayToObject(bad_utf8, "actions");
    cJSON *u_step = cJSON_CreateObject();
    cJSON_AddStringToObject(u_step, "type", "type_text");
    cJSON_AddStringToObject(u_step, "text", "ok\xff");
    cJSON_AddItemToArray(u_arr, u_step);
    assert(!jetkvm_api_actions_parse(bad_utf8, key_usage, NULL, NULL, &batch,
                                     reason, sizeof(reason)));
    cJSON_Delete(bad_utf8);

    char too_long[JETKVM_API_ACTION_MAX_TYPE_TEXT + 2U];
    memset(too_long, 'a', sizeof(too_long) - 1U);
    too_long[sizeof(too_long) - 1U] = '\0';
    cJSON *long_obj = cJSON_CreateObject();
    cJSON *l_arr = cJSON_AddArrayToObject(long_obj, "actions");
    cJSON *l_step = cJSON_CreateObject();
    cJSON_AddStringToObject(l_step, "type", "type_text");
    cJSON_AddStringToObject(l_step, "text", too_long);
    cJSON_AddItemToArray(l_arr, l_step);
    assert(!jetkvm_api_actions_parse(long_obj, key_usage, NULL, NULL, &batch,
                                     reason, sizeof(reason)));
    cJSON_Delete(long_obj);

    static const char *const bad_steps[] = {
        "{\"actions\":[123]}",
        "{\"actions\":[{\"type\":\"nope\"}]}",
        "{\"actions\":[{\"type\":\"type_text\",\"text\":\"\"}]}",
        "{\"actions\":[{\"type\":\"press_key\",\"keys\":\"badkey\"}]}",
        "{\"actions\":[{\"type\":\"press_key\",\"keys\":\"enter\",\"repeat\":0}]}",
        "{\"actions\":[{\"type\":\"press_key\",\"keys\":\"enter\",\"repeat\":51}]}",
        "{\"actions\":[{\"type\":\"key_down\",\"key\":\"\"}]}",
        "{\"actions\":[{\"type\":\"key_up\",\"key\":1}]}",
        "{\"actions\":[{\"type\":\"key_up\",\"key\":\"unknown\"}]}",
        "{\"actions\":[{\"type\":\"click\",\"x\":-1,\"y\":0}]}",
        "{\"actions\":[{\"type\":\"click\",\"x\":1,\"y\":1,\"button\":\"side\"}]}",
        "{\"actions\":[{\"type\":\"click\",\"x\":1,\"y\":1,\"count\":4}]}",
        "{\"actions\":[{\"type\":\"move_mouse\",\"x\":1.5,\"y\":2}]}",
        "{\"actions\":[{\"type\":\"scroll\",\"x\":1,\"y\":1,\"direction\":\"diag\"}]}",
        "{\"actions\":[{\"type\":\"scroll\",\"x\":1,\"y\":1,\"direction\":\"up\",\"amount\":31}]}",
        "{\"actions\":[{\"type\":\"wait_ms\",\"ms\":-1}]}",
        "{\"actions\":[{\"type\":\"wait_ms\",\"ms\":30001}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"mode\":\"none\"}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"on_timeout\":\"ignore\"}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"on_timeout\":\"\"}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"on_timeout\":123}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"on_timeout\":true}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"timeout_ms\":30001}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"threshold\":101}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"region\":\"1,2,3\"}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"size\":\"half\"}]}",
        "{\"actions\":[{\"type\":\"wait_for_screen\",\"quality\":0}]}",
        "{\"actions\":[{\"type\":\"screenshot\",\"quality\":101}]}",
    };
    for (size_t i = 0U; i < sizeof(bad_steps) / sizeof(bad_steps[0]); ++i) {
        assert(!parse_actions_json(bad_steps[i], NULL, &batch, reason,
                                   sizeof(reason)));
        assert(strstr(reason, "step 1:") != NULL);
    }

    const size_t timed_out_index = 1U;
    const unsigned stopped_at = jetkvm_api_action_step_number(timed_out_index);
    jetkvm_api_error_t timeout_err = { 0 };
    jetkvm_api_action_timeout_error(stopped_at, 3U, 1500U, &timeout_err);
    assert(timeout_err.status == 504);
    assert(timeout_err.code == JETKVM_API_ERROR_SCREEN_TIMEOUT);
    assert(timeout_err.code == -32006);
    assert(stopped_at == 2U);
    assert(jetkvm_api_action_step_number(0U) == 1U);
    unsigned message_step = 0U;
    unsigned message_total = 0U;
    assert(sscanf(timeout_err.message, "step %u of %u",
                  &message_step, &message_total) == 2);
    assert(message_step == stopped_at);
    assert(message_total == 3U);
    assert(strcmp(timeout_err.message,
                  "step 2 of 3 (wait_for_screen) timed out after 1500 ms; "
                  "the batch stopped") == 0);
}

static unsigned kept_frame(const jetkvm_api_action_type_t *steps, size_t count,
                           size_t *kept_index)
{
    jetkvm_api_returned_image_hold_t hold = { 0 };
    unsigned frame = 0U;
    unsigned kept = 0U;
    *kept_index = 0U;
    for (size_t i = 0U; i < count; ++i) {
        if (!jetkvm_api_returned_image_captures(&hold, steps[i])) {
            continue;
        }
        frame++;
        kept = frame;
        *kept_index = i;
        jetkvm_api_returned_image_note(&hold, steps[i], i);
    }
    assert(hold.step_index == *kept_index || kept == 0U);
    return kept;
}

static void test_returned_image_follows_the_screenshot_step(void)
{
    size_t kept_index = 0U;
    const jetkvm_api_action_type_t after_screenshot[] = {
        JETKVM_API_ACTION_PRESS_KEY,
        JETKVM_API_ACTION_WAIT_FOR_SCREEN,
        JETKVM_API_ACTION_SCREENSHOT,
        JETKVM_API_ACTION_PRESS_KEY,
        JETKVM_API_ACTION_WAIT_FOR_SCREEN,
    };
    assert(kept_frame(after_screenshot, 5U, &kept_index) == 2U);
    assert(kept_index == 2U);

    jetkvm_api_returned_image_hold_t hold = { 0 };
    assert(jetkvm_api_returned_image_captures(&hold,
                                              JETKVM_API_ACTION_WAIT_FOR_SCREEN));
    jetkvm_api_returned_image_note(&hold, JETKVM_API_ACTION_SCREENSHOT, 2U);
    assert(hold.source == JETKVM_API_RETURNED_IMAGE_SCREENSHOT);
    assert(!jetkvm_api_returned_image_captures(
        &hold, JETKVM_API_ACTION_WAIT_FOR_SCREEN));
    assert(jetkvm_api_returned_image_captures(&hold,
                                              JETKVM_API_ACTION_SCREENSHOT));

    const jetkvm_api_action_type_t two_shots[] = {
        JETKVM_API_ACTION_SCREENSHOT,
        JETKVM_API_ACTION_WAIT_FOR_SCREEN,
        JETKVM_API_ACTION_SCREENSHOT,
    };
    assert(kept_frame(two_shots, 3U, &kept_index) == 2U);
    assert(kept_index == 2U);

    const jetkvm_api_action_type_t waits_only[] = {
        JETKVM_API_ACTION_WAIT_FOR_SCREEN,
        JETKVM_API_ACTION_PRESS_KEY,
        JETKVM_API_ACTION_WAIT_FOR_SCREEN,
    };
    assert(kept_frame(waits_only, 3U, &kept_index) == 2U);
    assert(kept_index == 2U);

    const jetkvm_api_action_type_t no_image[] = {
        JETKVM_API_ACTION_PRESS_KEY,
        JETKVM_API_ACTION_WAIT_MS,
    };
    assert(kept_frame(no_image, 2U, &kept_index) == 0U);
}

static void test_action_text(void)
{
    char text[200];
    jetkvm_api_action_text("ls -la\n", text, sizeof(text));
    assert(strcmp(text, "ls -la\xe2\x86\xb5") == 0);
    jetkvm_api_action_text(
        "0123456789012345678901234567890123456789", text, sizeof(text));
    assert(strcmp(text, "0123456789012345678901234567890123456789") == 0);
    jetkvm_api_action_text(
        "0123456789012345678901234567890123456789x", text, sizeof(text));
    assert(strcmp(text, "0123456789012345678901234567890123456789"
                        "\xe2\x80\xa6") == 0);
    char umlauts[2 * 41 + 1];
    for (size_t i = 0U; i < 41U; ++i) {
        memcpy(umlauts + 2U * i, "\xc3\xa4", 2U);
    }
    umlauts[sizeof(umlauts) - 1U] = '\0';
    jetkvm_api_action_text(umlauts, text, sizeof(text));
    assert(strlen(text) == 80U + 3U);
    assert(memcmp(text + 80, "\xe2\x80\xa6", 3U) == 0);
    char small[8];
    jetkvm_api_action_text("abcdefghij", small, sizeof(small));
    assert(strlen(small) < sizeof(small));
}

static size_t terminal(const char *input, char *output, size_t capacity,
                       size_t *consumed)
{
    return jetkvm_api_terminal_text((const uint8_t *)input, strlen(input),
                                    output, capacity, consumed);
}

static void test_terminal_text(void)
{
    char text[128];
    size_t consumed = 0U;
    const char *colors = "\x1b[1;32muser@host\x1b[0m:~$ ls\r\nfile\r\n";
    terminal(colors, text, sizeof(text), &consumed);
    assert(strcmp(text, "user@host:~$ ls\nfile\n") == 0);
    assert(consumed == strlen(colors));

    terminal("done\n10%\r50%\r100%\n", text, sizeof(text), &consumed);
    assert(strcmp(text, "done\n100%\n") == 0);

    terminal("abc\b\bX\xc3\xa4\b!", text, sizeof(text), &consumed);
    assert(strcmp(text, "aX!") == 0);
    terminal("line\n\b\bx", text, sizeof(text), &consumed);
    assert(strcmp(text, "line\nx") == 0);

    /* The window title sequence ends with BEL or ESC \. */
    terminal("\x1b]0;title\x07" "a\x1b]0;t\x1b\\b", text, sizeof(text),
             &consumed);
    assert(strcmp(text, "ab") == 0);

    const char *cut = "ok\x1b[3";
    terminal(cut, text, sizeof(text), &consumed);
    assert(strcmp(text, "ok") == 0 && consumed == 2U);
    const char *cut_return = "ok\r";
    terminal(cut_return, text, sizeof(text), &consumed);
    assert(strcmp(text, "ok") == 0 && consumed == 2U);

    /* An escape without an end for more than 256 bytes is dropped, so it
     * cannot hold the output back for ever. */
    char endless[1 + 2 + 300 + 1];
    endless[0] = '\x1b';
    endless[1] = ']';
    memset(endless + 2, 'x', 301);
    endless[sizeof(endless) - 1U] = '\0';
    char long_text[400];
    size_t length = terminal(endless, long_text, sizeof(long_text), &consumed);
    assert(consumed == strlen(endless));
    assert(length == 302U && long_text[0] == ']');

    char tiny[4];
    length = terminal("abcdef", tiny, sizeof(tiny), &consumed);
    assert(length == 3U && strcmp(tiny, "abc") == 0 && consumed == 3U);
}

static void stream_write(jetkvm_api_stream_t *stream, const char *text,
                         int64_t now_ms)
{
    jetkvm_api_stream_write(stream, (const uint8_t *)text, strlen(text),
                            now_ms);
}

static void test_stream_returns_the_output_when_it_stops(void)
{
    uint8_t unread[2048];
    char text[JETKVM_API_STREAM_TEXT_CAPACITY];
    jetkvm_api_stream_t stream;
    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);

    jetkvm_api_stream_begin(&stream, true, 1000);
    assert(jetkvm_api_stream_wait_ms(&stream, 1000) == 5000);
    stream_write(&stream, "echo of ", 1010);
    stream_write(&stream, "ls", 1020);
    stream_write(&stream, "\r\nresult\r\n", 1030);
    assert(jetkvm_api_stream_wait_ms(&stream, 1030) == 300);
    assert(jetkvm_api_stream_wait_ms(&stream, 1329) == 1);
    assert(jetkvm_api_stream_wait_ms(&stream, 1330) == 0);
    jetkvm_api_stream_take(&stream, 1330, text, sizeof(text));
    assert(strcmp(text, "echo of ls\nresult\n") == 0);
}

static void test_stream_stops_at_the_maximum_wait_while_output_arrives(void)
{
    uint8_t unread[2048];
    char text[JETKVM_API_STREAM_TEXT_CAPACITY];
    jetkvm_api_stream_t stream;
    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);

    jetkvm_api_stream_begin(&stream, true, 0);
    int64_t now = 0;
    while (jetkvm_api_stream_wait_ms(&stream, now) > 0) {
        now += 100;
        stream_write(&stream, "x", now);
    }
    assert(now == 5000);
    jetkvm_api_stream_take(&stream, now, text, sizeof(text));
    static const char more[] =
        "\n[More output arrives. Call again without input to read it.]";
    assert(strncmp(text, "xxx", 3) == 0);
    assert(strcmp(text + strlen(text) - strlen(more), more) == 0);
}

static void test_stream_keeps_the_newest_output_past_its_limit(void)
{
    uint8_t unread[4096];
    char text[JETKVM_API_STREAM_TEXT_CAPACITY];
    jetkvm_api_stream_t stream;
    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);
    for (int i = 0; i < 1000; ++i) {
        char line[11];
        memset(line, 'a' + i % 26, 9);
        line[9] = '\n';
        line[10] = '\0';
        stream_write(&stream, line, i);
    }

    jetkvm_api_stream_begin(&stream, false, 5000);
    assert(jetkvm_api_stream_wait_ms(&stream, 5000) == 0);
    jetkvm_api_stream_take(&stream, 5000, text, sizeof(text));
    static const char notice[] =
        "[Older output was dropped. This is the newest 2 KB.]\n";
    static const char end[] = "kkkkkkkkk\nlllllllll\n";
    assert(strncmp(text, notice, strlen(notice)) == 0);
    const char *body = text + strlen(notice);
    assert(strlen(body) == 2048U);
    assert(strcmp(body + 2048U - strlen(end), end) == 0);

    char large[4096];
    memset(large, 'z', sizeof(large) - 1U);
    large[0] = 'y';
    large[sizeof(large) - 1U] = '\0';
    stream_write(&stream, large, 6000);
    jetkvm_api_stream_begin(&stream, false, 7000);
    jetkvm_api_stream_take(&stream, 7000, text, sizeof(text));
    body = text + strlen(notice);
    assert(strlen(body) == 2048U && strchr(body, 'y') == NULL);
}

static void test_stream_read_without_input_returns_only_new_output(void)
{
    uint8_t unread[2048];
    char text[JETKVM_API_STREAM_TEXT_CAPACITY];
    jetkvm_api_stream_t stream;
    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);
    stream_write(&stream, "first\n", 0);

    jetkvm_api_stream_begin(&stream, false, 1000);
    assert(jetkvm_api_stream_wait_ms(&stream, 1000) == 0);
    jetkvm_api_stream_take(&stream, 1000, text, sizeof(text));
    assert(strcmp(text, "first\n") == 0);

    jetkvm_api_stream_begin(&stream, false, 2000);
    assert(jetkvm_api_stream_wait_ms(&stream, 2000) == 5000);
    assert(jetkvm_api_stream_wait_ms(&stream, 7000) == 0);
    jetkvm_api_stream_take(&stream, 7000, text, sizeof(text));
    assert(strcmp(text, "No new output. Call again without input to wait "
                        "for more.") == 0);

    jetkvm_api_stream_begin(&stream, false, 8000);
    stream_write(&stream, "second\n", 8010);
    assert(jetkvm_api_stream_wait_ms(&stream, 8010) == 300);
    jetkvm_api_stream_take(&stream, 8310, text, sizeof(text));
    assert(strcmp(text, "second\n") == 0);
}

static void test_stream_reports_the_end_of_the_session(void)
{
    uint8_t unread[2048];
    char text[JETKVM_API_STREAM_TEXT_CAPACITY];
    jetkvm_api_stream_t stream;
    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);

    jetkvm_api_stream_begin(&stream, true, 0);
    stream_write(&stream, "logout\r\n", 10);
    assert(jetkvm_api_stream_end(&stream, "the shell exited."));
    assert(!jetkvm_api_stream_end(&stream, "a second close"));
    stream_write(&stream, "after the end", 20);
    assert(jetkvm_api_stream_wait_ms(&stream, 20) == 0);
    assert(!stream.reported);
    jetkvm_api_stream_take(&stream, 20, text, sizeof(text));
    assert(strcmp(text, "logout\n[The session ended: the shell exited. The "
                        "next call starts a new session.]") == 0);
    assert(stream.reported);

    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);
    stream_write(&stream, "open line", 0);
    assert(jetkvm_api_stream_end(&stream, NULL));
    jetkvm_api_stream_begin(&stream, false, 10);
    jetkvm_api_stream_take(&stream, 10, text, sizeof(text));
    assert(strcmp(text, "open line\n[The session ended: the other side "
                        "closed it. The next call starts a new session.]") ==
           0);
}

static void test_stream_keeps_the_output_of_a_session_that_ended_unread(void)
{
    uint8_t unread[2048];
    char text[JETKVM_API_STREAM_TEXT_CAPACITY];
    jetkvm_api_stream_t stream;
    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);
    stream_write(&stream, "last words", 0);
    assert(jetkvm_api_stream_end(&stream, "The shell exited"));

    const size_t size =
        jetkvm_api_stream_last_words(&stream, text, sizeof(text));
    assert(strcmp(text, "last words\n[The earlier session ended: The shell "
                        "exited. This is a new session.]\n") == 0);
    assert(size == strlen(text) && stream.reported);

    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);
    char large[1500];
    memset(large, 'x', sizeof(large) - 1U);
    large[sizeof(large) - 1U] = '\0';
    stream_write(&stream, large, 1);
    stream_write(&stream, "tail\n", 2);
    assert(jetkvm_api_stream_end(&stream, "The shell exited"));
    jetkvm_api_stream_last_words(&stream, text, sizeof(text));
    static const char notice[] =
        "[Older output was dropped. This is the newest 1 KB.]\nx";
    static const char end[] =
        "xtail\n[The earlier session ended: The shell exited. This is a new "
        "session.]\n";
    assert(strncmp(text, notice, strlen(notice)) == 0);
    assert(strlen(text) == strlen(notice) - 1U + 1024U + strlen(end) - 6U);
    assert(strcmp(text + strlen(text) - strlen(end), end) == 0);
}

static void test_stream_joins_what_arrives_in_parts(void)
{
    uint8_t unread[2048];
    char text[JETKVM_API_STREAM_TEXT_CAPACITY];
    jetkvm_api_stream_t stream;
    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);

    stream_write(&stream, "start\n10%\r", 0);
    stream_write(&stream, "50%\r", 1);
    stream_write(&stream, "100%\r\n", 2);
    jetkvm_api_stream_begin(&stream, false, 1000);
    jetkvm_api_stream_take(&stream, 1000, text, sizeof(text));
    assert(strcmp(text, "start\n100%\n") == 0);

    stream_write(&stream, "red: \x1b[3", 2000);
    jetkvm_api_stream_begin(&stream, false, 3000);
    jetkvm_api_stream_take(&stream, 3000, text, sizeof(text));
    assert(strcmp(text, "red: ") == 0);
    /* The half of the escape sequence that stays is not new output. */
    jetkvm_api_stream_begin(&stream, false, 4000);
    assert(jetkvm_api_stream_wait_ms(&stream, 4000) == 5000);
    stream_write(&stream, "1mtext", 4010);
    jetkvm_api_stream_take(&stream, 4310, text, sizeof(text));
    assert(strcmp(text, "text") == 0);

    stream_write(&stream, "a\xff" "b\xc3", 5000);
    stream_write(&stream, "\xa4", 5001);
    stream_write(&stream, " \xed\xa0\x80 \xe2\x82\xac \xf0\x9f\x98\x80 \xe2\x82", 5002);
    jetkvm_api_stream_begin(&stream, false, 6000);
    jetkvm_api_stream_take(&stream, 6000, text, sizeof(text));
    assert(strcmp(text, "a?b\xc3\xa4 ??? \xe2\x82\xac \xf0\x9f\x98\x80 ") ==
           0);
    jetkvm_api_stream_begin(&stream, false, 7000);
    assert(jetkvm_api_stream_wait_ms(&stream, 7000) == 5000);
    stream_write(&stream, "\xac.", 7001);
    jetkvm_api_stream_take(&stream, 7400, text, sizeof(text));
    assert(strcmp(text, "\xe2\x82\xac.") == 0);

    stream_write(&stream, "end \xf0\x9f", 8000);
    jetkvm_api_stream_end(&stream, "The shell exited");
    jetkvm_api_stream_take(&stream, 8000, text, sizeof(text));
    assert(strncmp(text, "end ??\n[The session ended:", 26) == 0);
}

static void test_stream_takes_whole_characters_into_a_short_text(void)
{
    uint8_t unread[2048];
    char text[JETKVM_API_STREAM_REASON_CAPACITY + 64U + 6U];
    jetkvm_api_stream_t stream;
    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 0);
    stream_write(&stream, "abc\xe2\x82\xac" "de", 0);
    jetkvm_api_stream_begin(&stream, false, 1000);
    jetkvm_api_stream_take(&stream, 1000, text, sizeof(text));
    assert(strncmp(text, "abc", 3) == 0 && text[3] != '\xe2');
    jetkvm_api_stream_begin(&stream, false, 2000);
    jetkvm_api_stream_take(&stream, 2000, text, sizeof(text));
    assert(strncmp(text, "\xe2\x82\xac" "d", 4) == 0);
}

static void test_stream_is_idle_10_minutes_after_its_last_call(void)
{
    uint8_t unread[128];
    jetkvm_api_stream_t stream;
    jetkvm_api_stream_start(&stream, unread, sizeof(unread) / 2U, 1000);
    assert(!jetkvm_api_stream_idle(&stream, 1000 + 599999));
    assert(jetkvm_api_stream_idle(&stream, 1000 + 600000));
    jetkvm_api_stream_begin(&stream, false, 500000);
    stream_write(&stream, "output is not a call", 900000);
    assert(!jetkvm_api_stream_idle(&stream, 1000000));
    assert(jetkvm_api_stream_idle(&stream, 1100000));
}

static void test_caret_text(void)
{
    char text[32];
    jetkvm_api_caret_text("ls -l\n\x03q\x1b", text, sizeof(text));
    assert(strcmp(text, "ls -l\n^Cq^[") == 0);
    jetkvm_api_caret_text("\x03\x03\x03", text, 6U);
    assert(strcmp(text, "^C^C") == 0);
}

int main(void)
{
    test_bearer_header();
    test_secret_text();
    test_tokens();
    test_stored_tokens_are_checked();
    test_expiry();
    test_time_text();
    test_method_roles();
    test_person_input_hold();
    test_screen_points();
    test_screen_regions();
    test_screen_view_area();
    test_region_text();
    test_screenshot_params();
    test_wait_params();
    test_key_combinations();
    test_action_points();
    test_key_hold();
    test_actions_parse();
    test_returned_image_follows_the_screenshot_step();
    test_action_text();
    test_terminal_text();
    test_stream_returns_the_output_when_it_stops();
    test_stream_stops_at_the_maximum_wait_while_output_arrives();
    test_stream_keeps_the_newest_output_past_its_limit();
    test_stream_read_without_input_returns_only_new_output();
    test_stream_reports_the_end_of_the_session();
    test_stream_keeps_the_output_of_a_session_that_ended_unread();
    test_stream_joins_what_arrives_in_parts();
    test_stream_takes_whole_characters_into_a_short_text();
    test_stream_is_idle_10_minutes_after_its_last_call();
    test_caret_text();
    puts("JetKVM API core: OK");
    return 0;
}
