#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "jetkvm_api_core.h"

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
    assert(!refused(JETKVM_API_ROLE_ADMIN, "getUsbDebuggingState", &error));
    assert(refused(JETKVM_API_ROLE_NONE, "ping", &error));
    assert(refused(JETKVM_API_ROLE_WEB_UI, "ping", &error));

    assert(jetkvm_api_method_is_input("wheelReport"));
    assert(jetkvm_api_method_is_input("runKeyboardMacro"));
    assert(refused(JETKVM_API_ROLE_VIEW, "runKeyboardMacro", &error));
    assert(!refused(JETKVM_API_ROLE_CONTROL, "runKeyboardMacro", &error));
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
    test_region_text();
    test_key_combinations();
    test_action_text();
    test_terminal_text();
    puts("JetKVM API core: OK");
    return 0;
}
