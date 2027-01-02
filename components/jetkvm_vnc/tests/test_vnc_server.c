#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include "jetkvm_control.h"
#include "jetkvm_hid_input.h"
#include "jetkvm_vnc.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "rfb_auth.h"
#include "rfb_codec.h"
#include "webrtc_viewer.h"

#define MODE_WIDTH 128U
#define MODE_HEIGHT 96U
#define STRIDE (MODE_WIDTH * 3U / 2U)

int vnc_test_port;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static webrtc_viewer_callbacks_t s_callbacks;
static webrtc_viewer_state_t s_state = {
    .hid_generation = 7, .mode_valid = true, .width = MODE_WIDTH, .height = MODE_HEIGHT};
static uint32_t s_session;
static webrtc_viewer_format_t s_format;
static uint8_t s_quality;
static jetkvm_hidrpc_event_t s_events[64];
static size_t s_event_count;
static unsigned s_refusals;
static jetkvm_keyboard_led_state_t s_leds;
static bool s_admits = true;
static int64_t s_clock_offset_us;
static jetkvm_vnc_context_t s_rpc;
static uint8_t s_stored[16];
static size_t s_stored_size;
static bool s_storage_fails;
static bool s_storage_removal_fails;

int64_t esp_timer_get_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000LL + now.tv_nsec / 1000 +
           __atomic_load_n(&s_clock_offset_us, __ATOMIC_SEQ_CST);
}

static void advance(int64_t us)
{
    __atomic_add_fetch(&s_clock_offset_us, us, __ATOMIC_SEQ_CST);
}

void esp_fill_random(void *buffer, size_t size) { memset(buffer, 0x5a, size); }

typedef struct {
    void (*entry)(void *);
    void *argument;
} start_t;
static void *start_task(void *memory)
{
    const start_t start = *(start_t *)memory;
    free(memory);
    start.entry(start.argument);
    return NULL;
}
int xTaskCreatePinnedToCoreWithCaps(void (*entry)(void *), const char *name, uint32_t stack,
                                    void *argument, unsigned priority, TaskHandle_t *task,
                                    int core, unsigned caps)
{
    (void)name, (void)stack, (void)priority, (void)core, (void)caps;
    static pthread_t thread;
    start_t *start = malloc(sizeof(*start));
    *start = (start_t) {entry, argument};
    *task = &thread;
    return pthread_create(&thread, NULL, start_task, start) == 0 ? pdPASS : 0;
}

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle)
{
    (void)mode;
    assert(strcmp(name, "jk_vnc") == 0);
    *handle = 1;
    return ESP_OK;
}
void nvs_close(nvs_handle_t handle) { (void)handle; }
esp_err_t nvs_commit(nvs_handle_t handle) { (void)handle; return ESP_OK; }
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *value, size_t *size)
{
    (void)handle, (void)key;
    if (s_stored_size == 0U) {
        return ESP_FAIL;
    }
    assert(s_stored_size <= *size);
    memcpy(value, s_stored, s_stored_size);
    *size = s_stored_size;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t size)
{
    (void)handle, (void)key;
    if (s_storage_fails) {
        return ESP_FAIL;
    }
    assert(size <= sizeof(s_stored));
    memcpy(s_stored, value, size);
    s_stored_size = size;
    return s_storage_removal_fails ? ESP_ERR_NVS_REMOVE_FAILED : ESP_OK;
}

bool jetkvm_access_admits_socket(int fd) { (void)fd; return __atomic_load_n(&s_admits, __ATOMIC_SEQ_CST); }
void jetkvm_control_set_default_vnc_context(const jetkvm_vnc_context_t *context) { s_rpc = *context; }
const jetkvm_keyboard_layout_t *jetkvm_control_typing_layout(
    const jetkvm_control_context_t *context, jetkvm_keyboard_system_t *system)
{
    (void)context, (void)system;
    return jetkvm_keyboard_layout_find("en-US");
}

jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_event(
    uint32_t generation, const jetkvm_hidrpc_event_t *event)
{
    assert(generation == 7U);
    pthread_mutex_lock(&s_lock);
    const bool refused = s_refusals != 0U;
    if (refused) {
        --s_refusals;
    } else {
        assert(s_event_count < 64U);
        s_events[s_event_count++] = *event;
    }
    pthread_mutex_unlock(&s_lock);
    return refused ? JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL : JETKVM_HID_INPUT_SUBMIT_ACCEPTED;
}
jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_movement(
    uint32_t generation, const jetkvm_hidrpc_event_t *event)
{
    return jetkvm_hid_input_submit_event(generation, event);
}
bool jetkvm_hid_input_get_keyboard_led_state(jetkvm_keyboard_led_state_t *state, void *ctx)
{
    (void)ctx;
    pthread_mutex_lock(&s_lock);
    *state = s_leds;
    pthread_mutex_unlock(&s_lock);
    return true;
}

void webrtc_viewer_set_callbacks(const webrtc_viewer_callbacks_t *callbacks) { s_callbacks = *callbacks; }
esp_err_t webrtc_viewer_open(uint32_t *session_id)
{
    static uint32_t last;
    pthread_mutex_lock(&s_lock);
    s_session = *session_id = ++last;
    pthread_mutex_unlock(&s_lock);
    return ESP_OK;
}
void webrtc_viewer_close(uint32_t session_id)
{
    pthread_mutex_lock(&s_lock);
    if (s_session == session_id) {
        s_session = 0;
    }
    pthread_mutex_unlock(&s_lock);
}
bool webrtc_viewer_get_state(uint32_t session_id, webrtc_viewer_state_t *state)
{
    pthread_mutex_lock(&s_lock);
    *state = s_state;
    const bool active = s_session == session_id;
    pthread_mutex_unlock(&s_lock);
    return active;
}
void webrtc_viewer_set_format(uint32_t session_id, webrtc_viewer_format_t format, uint8_t quality)
{
    (void)session_id;
    pthread_mutex_lock(&s_lock);
    s_format = format;
    s_quality = quality;
    pthread_mutex_unlock(&s_lock);
}
void webrtc_viewer_wake(void) {}

static uint32_t session(void)
{
    pthread_mutex_lock(&s_lock);
    const uint32_t value = s_session;
    pthread_mutex_unlock(&s_lock);
    return value;
}

static void set_state(bool valid, uint16_t width, uint16_t height)
{
    pthread_mutex_lock(&s_lock);
    s_state.mode_valid = valid;
    s_state.width = width;
    s_state.height = height;
    pthread_mutex_unlock(&s_lock);
}

#define WAIT_FOR(condition) do { \
    int tries_ = 0; \
    while (!(condition)) { \
        assert(++tries_ < 5000); \
        usleep(1000); \
    } \
} while (0)

static int dial(void)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    const struct sockaddr_in address = {
        .sin_family = AF_INET, .sin_port = htons((uint16_t)vnc_test_port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    const struct timeval timeout = {.tv_sec = 5};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    WAIT_FOR(connect(fd, (const struct sockaddr *)&address, sizeof(address)) == 0);
    return fd;
}
static void take(int fd, void *data, size_t size)
{
    assert(recv(fd, data, size, MSG_WAITALL) == (ssize_t)size);
}
static void give(int fd, const void *data, size_t size)
{
    assert(send(fd, data, size, MSG_NOSIGNAL) == (ssize_t)size);
}
#define GIVE(fd, ...) give(fd, (const uint8_t[]) {__VA_ARGS__}, sizeof((const uint8_t[]) {__VA_ARGS__}))
static void expect_closed(int fd)
{
    uint8_t rest[256];
    ssize_t size;
    while ((size = recv(fd, rest, sizeof(rest), 0)) > 0) {
    }
    assert(size == 0 || errno == ECONNRESET);
    close(fd);
}
static bool silent(int fd)
{
    struct pollfd poll_fd = {.fd = fd, .events = POLLIN};
    return poll(&poll_fd, 1, 250) == 0;
}

static uint32_t sign_in(int fd, const char *version, const char *password)
{
    uint8_t bytes[16];
    take(fd, bytes, 12);
    assert(memcmp(bytes, "RFB 003.008\n", 12) == 0);
    give(fd, version, 12);
    if (version[10] == '3') {
        take(fd, bytes, 4);
        assert(rfb_get32(bytes) == 2);
    } else {
        take(fd, bytes, 2);
        assert(bytes[0] == 1 && bytes[1] == 2);
        GIVE(fd, 2);
    }
    take(fd, bytes, 16);
    uint8_t key[8] = {0};
    for (size_t i = 0; i < strlen(password); ++i) {
        for (unsigned bit = 0; bit < 8U; ++bit) {
            key[i] = (uint8_t)(key[i] | (password[i] >> bit & 1) << (7U - bit));
        }
    }
    uint8_t response[16];
    rfb_des_encrypt(key, bytes, response);
    rfb_des_encrypt(key, bytes + 8, response + 8);
    give(fd, response, 16);
    take(fd, bytes, 4);
    return rfb_get32(bytes);
}

static void read_init(int fd, uint16_t width, uint16_t height)
{
    uint8_t bytes[64];
    take(fd, bytes, 24);
    assert(rfb_get16(bytes) == width && rfb_get16(bytes + 2) == height);
    assert(bytes[4] == 32 && bytes[7] == 1);
    const uint32_t size = rfb_get32(bytes + 20);
    assert(size == strlen("JetKVM (test)"));
    take(fd, bytes, size);
    assert(memcmp(bytes, "JetKVM (test)", size) == 0);
}

static int view(const char *version)
{
    const int fd = dial();
    assert(sign_in(fd, version, "secret") == 0);
    GIVE(fd, 1);
    read_init(fd, s_state.width, s_state.height);
    return fd;
}

static void set_encodings(int fd, const int32_t *list, uint16_t count)
{
    uint8_t bytes[4 + 4 * 16] = {2, 0, 0, (uint8_t)count};
    for (size_t i = 0; i < count; ++i) {
        rfb_put32(bytes + 4U + 4U * i, (uint32_t)list[i]);
    }
    give(fd, bytes, 4U + 4U * count);
}
#define ENCODINGS(fd, ...) set_encodings(fd, (const int32_t[]) {__VA_ARGS__}, \
    sizeof((const int32_t[]) {__VA_ARGS__}) / sizeof(int32_t))

static void ask(int fd, bool incremental)
{
    GIVE(fd, 3, incremental, 0, 0, 0, 0, 0, MODE_WIDTH, 0, MODE_HEIGHT);
}

static void expect_rectangle(int fd, uint16_t width, uint16_t height, int32_t encoding)
{
    uint8_t bytes[16];
    take(fd, bytes, sizeof(bytes));
    assert(bytes[0] == 0 && rfb_get16(bytes + 2) == 1);
    assert(rfb_get16(bytes + 8) == width && rfb_get16(bytes + 10) == height);
    assert((int32_t)rfb_get32(bytes + 12) == encoding);
}

static bool format_is(webrtc_viewer_format_t format)
{
    pthread_mutex_lock(&s_lock);
    const bool same = s_format == format;
    pthread_mutex_unlock(&s_lock);
    return same;
}

static void wait_ready(void) { WAIT_FOR(s_callbacks.ready(s_callbacks.ctx)); }

static bool offer(const void *data, size_t size, uint16_t width, uint16_t height, bool jpeg,
                  bool start)
{
    return s_callbacks.frame(&(webrtc_viewer_frame_t) {
        .data = data, .size = size, .width = width, .height = height, .jpeg = jpeg,
        .keyframe = start, .stream_start = start}, s_callbacks.ctx);
}

static size_t event_count(void)
{
    pthread_mutex_lock(&s_lock);
    const size_t count = s_event_count;
    pthread_mutex_unlock(&s_lock);
    return count;
}

static jetkvm_hidrpc_event_t event_at(size_t index)
{
    pthread_mutex_lock(&s_lock);
    assert(index < s_event_count);
    const jetkvm_hidrpc_event_t event = s_events[index];
    pthread_mutex_unlock(&s_lock);
    return event;
}

static void wait_events(size_t count) { WAIT_FOR(event_count() >= count); }

static void clear_events(void)
{
    pthread_mutex_lock(&s_lock);
    s_event_count = 0;
    pthread_mutex_unlock(&s_lock);
}

static void test_settings(void)
{
    jetkvm_vnc_state_t state;
    s_rpc.get_state(&state, NULL);
    assert(!state.enabled && !state.password_set && state.port == vnc_test_port && !state.error);
    assert(strcmp(s_rpc.set_enabled(true, NULL), "set a VNC password first") == 0);
    assert(s_rpc.set_password("123456789", NULL) != NULL);
    s_storage_fails = true;
    assert(s_rpc.set_password("secret", NULL) != NULL);
    s_rpc.get_state(&state, NULL);
    assert(!state.password_set);
    s_storage_fails = false;
    s_storage_removal_fails = true;
    assert(s_rpc.set_password("secret", NULL) == NULL);
    s_rpc.get_state(&state, NULL);
    assert(state.password_set);
    s_storage_removal_fails = false;
    assert(s_rpc.set_enabled(true, NULL) == NULL);
    s_rpc.get_state(&state, NULL);
    assert(state.enabled && state.password_set);
    assert(s_stored[0] == 1U && strcmp((const char *)s_stored + 1, "secret") == 0);
}

static void test_password(void)
{
    const char *versions[] = {"RFB 003.008\n", "RFB 003.007\n", "RFB 003.003\n"};
    for (size_t i = 0; i < 3U; ++i) {
        const int fd = dial();
        uint8_t bytes[4];
        const int64_t start = esp_timer_get_time();
        assert(sign_in(fd, versions[i], "Secret") == 1);
        assert(esp_timer_get_time() - start >= 1900000);
        if (i == 0U) {
            take(fd, bytes, 4);
            assert(rfb_get32(bytes) == strlen("Wrong password"));
        }
        expect_closed(fd);
        assert(session() == 0);
    }
    const int fd = dial();
    give(fd, "GET / HTTP/1.1\r\n", 16);
    expect_closed(fd);
}

static void test_h264(void)
{
    const int fd = view("RFB 003.003\n");
    ENCODINGS(fd, 50, 7, -24, 16, -223);
    WAIT_FOR(format_is(WEBRTC_VIEWER_FORMAT_H264));
    assert(!s_callbacks.ready(s_callbacks.ctx));
    assert(!offer("early", 5, MODE_WIDTH, MODE_HEIGHT, false, true));

    ask(fd, false);
    wait_ready();
    assert(offer("keyframe", 8, MODE_WIDTH, MODE_HEIGHT, false, true));
    uint8_t bytes[16];
    expect_rectangle(fd, MODE_WIDTH, MODE_HEIGHT, 50);
    take(fd, bytes, 16);
    assert(rfb_get32(bytes) == 8 && rfb_get32(bytes + 4) == 1);
    assert(memcmp(bytes + 8, "keyframe", 8) == 0);
    assert(!s_callbacks.ready(s_callbacks.ctx));

    ask(fd, true);
    wait_ready();
    assert(offer("bigger", 6, 1920, 1080, false, true));
    expect_rectangle(fd, 1920, 1080, -223);
    assert(!s_callbacks.ready(s_callbacks.ctx));
    ENCODINGS(fd, 50, 7, -24, -223);
    ask(fd, true);
    expect_rectangle(fd, 1920, 1080, 50);
    take(fd, bytes, 14);
    assert(memcmp(bytes + 8, "bigger", 6) == 0);

    static uint8_t large[CONFIG_WEBRTC_TRANSPORT_MAX_AU_BYTES];
    static uint8_t received[sizeof(large)];
    for (size_t i = 0; i < sizeof(large); ++i) {
        large[i] = (uint8_t)(i * 7U ^ i >> 9);
    }
    ask(fd, true);
    wait_ready();
    assert(offer(large, sizeof(large), 1920, 1080, false, false));
    expect_rectangle(fd, 1920, 1080, 50);
    take(fd, bytes, 8);
    assert(rfb_get32(bytes) == sizeof(large) && rfb_get32(bytes + 4) == 0);
    take(fd, received, sizeof(large));
    assert(memcmp(large, received, sizeof(large)) == 0);
    close(fd);
    WAIT_FOR(session() == 0);
}

static void test_jpeg(void)
{
    const int fd = view("RFB 003.008\n");
    ENCODINGS(fd, 7, 50, -26, 16);
    WAIT_FOR(format_is(WEBRTC_VIEWER_FORMAT_JPEG));
    assert(s_quality == 80);
    ask(fd, false);
    uint8_t bytes[8];
    for (unsigned round = 0; round < 2U; ++round) {
        wait_ready();
        assert(offer("jpeg1", 5, MODE_WIDTH, MODE_HEIGHT, true, false));
        expect_rectangle(fd, MODE_WIDTH, MODE_HEIGHT, 7);
        take(fd, bytes, 7);
        assert(bytes[0] == 0x90 && bytes[1] == 5 && memcmp(bytes + 2, "jpeg1", 5) == 0);

        ask(fd, true);
        wait_ready();
        assert(offer("jpeg1", 5, MODE_WIDTH, MODE_HEIGHT, true, false));
        assert(silent(fd) && s_callbacks.ready(s_callbacks.ctx));
        ask(fd, false);
        usleep(50000);
    }
    assert(offer("jpeg2", 5, 64, 64, true, false));
    expect_closed(fd);
    WAIT_FOR(session() == 0);
}

static uint8_t s_picture[STRIDE * MODE_HEIGHT];
static void offer_pixels(void)
{
    s_callbacks.pixels(&(webrtc_viewer_pixels_t) {
        .data = s_picture, .stride = STRIDE, .width = MODE_WIDTH, .height = MODE_HEIGHT},
        s_callbacks.ctx);
}

static unsigned read_tiles(int fd, bool first, int32_t encoding, unsigned pixel_bytes)
{
    uint8_t bytes[64 * 64 * 4];
    take(fd, bytes, 4);
    const unsigned count = rfb_get16(bytes + 2);
    for (unsigned i = 0; i < count; ++i) {
        take(fd, bytes, 12);
        const size_t pixels = (size_t)rfb_get16(bytes + 4) * rfb_get16(bytes + 6);
        assert(pixels != 0U && (int32_t)rfb_get32(bytes + 8) == encoding);
        size_t size = pixels * pixel_bytes;
        if (encoding == RFB_ENCODING_ZRLE) {
            take(fd, bytes, 4);
            size = rfb_get32(bytes);
        }
        take(fd, bytes, size);
        if (encoding == RFB_ENCODING_ZRLE) {
            assert((bytes[0] == 0x78) == (first && i == 0U));
        }
    }
    return count;
}

static void test_pixels(void)
{
    const int fd = view("RFB 003.008\n");
    ENCODINGS(fd, 16, 7, -223);
    ask(fd, false);
    WAIT_FOR(format_is(WEBRTC_VIEWER_FORMAT_PIXELS));
    wait_ready();
    memset(s_picture, 128, sizeof(s_picture));
    offer_pixels();
    assert(read_tiles(fd, true, RFB_ENCODING_ZRLE, 0) == 4);
    ask(fd, true);
    wait_ready();
    offer_pixels();
    assert(silent(fd));
    s_picture[1] ^= 0x40;
    offer_pixels();
    assert(read_tiles(fd, false, RFB_ENCODING_ZRLE, 0) == 1);

    ENCODINGS(fd, 0, -223);
    GIVE(fd, 0, 0, 0, 0, 16, 16, 0, 1, 0, 31, 0, 63, 0, 31, 11, 5, 0, 0, 0, 0);
    ask(fd, true);
    wait_ready();
    offer_pixels();
    assert(read_tiles(fd, false, RFB_ENCODING_RAW, 2) == 4);

    set_state(false, 0, 0);
    ask(fd, true);
    advance(1100000);
    assert(read_tiles(fd, false, RFB_ENCODING_RAW, 2) == 4);
    ask(fd, true);
    assert(silent(fd));
    set_state(true, MODE_WIDTH, MODE_HEIGHT);
    offer_pixels();
    assert(read_tiles(fd, false, RFB_ENCODING_RAW, 2) == 4);

    ask(fd, true);
    wait_ready();
    assert(offer("h264", 4, 1920, 1080, false, true));
    assert(read_tiles(fd, false, RFB_ENCODING_RAW, 2) == 4);
    ask(fd, true);
    wait_ready();
    offer_pixels();
    assert(read_tiles(fd, false, RFB_ENCODING_RAW, 2) == 4);
    GIVE(fd, 99);
    expect_closed(fd);
    WAIT_FOR(session() == 0);
}

static void test_still_pixels(void)
{
    const int fd = view("RFB 003.008\n");
    set_encodings(fd, (const int32_t[]) {RFB_ENCODING_ZRLE}, 1);
    WAIT_FOR(format_is(WEBRTC_VIEWER_FORMAT_PIXELS));
    ask(fd, false);
    wait_ready();
    offer_pixels();
    (void)read_tiles(fd, true, RFB_ENCODING_ZRLE, 0);
    ask(fd, true);
    wait_ready();
    pthread_mutex_lock(&s_lock);
    usleep(20000);
    offer_pixels();
    assert(!s_callbacks.ready(s_callbacks.ctx));
    pthread_mutex_unlock(&s_lock);
    wait_ready();
    close(fd);
    WAIT_FOR(session() == 0U);
}

static void test_pixels_after_jpeg(void)
{
    const int fd = view("RFB 003.008\n");
    ENCODINGS(fd, 7, 16, -26);
    WAIT_FOR(format_is(WEBRTC_VIEWER_FORMAT_JPEG));
    ask(fd, false);
    wait_ready();
    offer_pixels();
    assert(read_tiles(fd, true, RFB_ENCODING_ZRLE, 0) == 4);

    ask(fd, true);
    wait_ready();
    assert(offer("jpeg1", 5, MODE_WIDTH, MODE_HEIGHT, true, false));
    expect_rectangle(fd, MODE_WIDTH, MODE_HEIGHT, 7);
    uint8_t bytes[7];
    take(fd, bytes, sizeof(bytes));

    ask(fd, true);
    wait_ready();
    offer_pixels();
    assert(read_tiles(fd, false, RFB_ENCODING_ZRLE, 0) == 4);
    GIVE(fd, 99);
    expect_closed(fd);
    WAIT_FOR(session() == 0);
}

static void test_input(void)
{
    const int fd = view("RFB 003.008\n");
    clear_events();
    ENCODINGS(fd, -258, -261);
    ask(fd, true);
    expect_rectangle(fd, 0, 0, -258);
    ask(fd, true);
    expect_rectangle(fd, 0, 0, -261);
    uint8_t led;
    take(fd, &led, 1);
    assert(led == 0);
    ask(fd, true);
    pthread_mutex_lock(&s_lock);
    s_leds.caps_lock = true;
    pthread_mutex_unlock(&s_lock);
    expect_rectangle(fd, 0, 0, -261);
    take(fd, &led, 1);
    assert(led == 4);
    pthread_mutex_lock(&s_lock);
    s_leds.caps_lock = false;
    s_refusals = 30;
    pthread_mutex_unlock(&s_lock);

    GIVE(fd, 4, 1, 0, 0, 0, 0, 0, 'a');
    GIVE(fd, 4, 0, 0, 0, 0, 0, 0, 'a');
    wait_events(1);
    WAIT_FOR(event_at(event_count() - 1U).data.keyboard.keys[0] == 0);
    assert(event_at(0).type == JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT);
    usleep(20000);
    clear_events();
    GIVE(fd, 255, 0, 0, 1, 0, 0, 0, 'z', 0, 0, 0, 0x15);
    wait_events(1);
    assert(event_at(0).data.keyboard.keys[0] == 0x1c);
    GIVE(fd, 255, 0, 0, 0, 0, 0, 0, 'z', 0, 0, 0, 0x15);
    wait_events(2);
    clear_events();

    GIVE(fd, 6, 0, 0, 0, 0, 0, 0, 3, 'x');
    usleep(20000);
    GIVE(fd, 'y', 'z', 248, 0, 0, 0, 0, 0, 0, 0, 2, 1, 1, 5, 4);
    GIVE(fd, 0, MODE_WIDTH - 1, 0, 0);
    wait_events(1);
    assert(event_at(0).type == JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT);
    assert(event_at(0).data.abs_mouse.x == 32767 && event_at(0).data.abs_mouse.y == 0);
    assert(event_at(0).data.abs_mouse.buttons == 2);
    GIVE(fd, 5, 0x10, 0, 0, 0, MODE_HEIGHT);
    wait_events(3);
    assert(event_at(1).data.abs_mouse.x == 0 && event_at(1).data.abs_mouse.y == 32767);
    assert(event_at(1).data.abs_mouse.buttons == 0);
    assert(event_at(2).type == JETKVM_HIDRPC_EVENT_WHEEL_REPORT);
    assert(event_at(2).data.wheel.wheel_y == -1 && event_at(2).data.wheel.wheel_x == 0);
    close(fd);
    WAIT_FOR(session() == 0);
}

static void test_sessions(void)
{
    int idle[5];
    for (size_t i = 0; i < 5U; ++i) {
        idle[i] = dial();
        uint8_t version[12];
        take(idle[i], version, 12);
    }
    expect_closed(idle[0]);
    expect_closed(idle[1]);

    const int first = view("RFB 003.008\n");
    const int second = view("RFB 003.008\n");
    expect_closed(first);
    assert(session() != 0);

    pthread_mutex_lock(&s_lock);
    s_session = 1000;
    pthread_mutex_unlock(&s_lock);
    expect_closed(second);
    assert(session() == 1000);

    const int third = view("RFB 003.008\n");
    assert(session() != 1000);
    assert(s_rpc.set_password("other", NULL) == NULL);
    expect_closed(third);
    assert(s_rpc.set_password("secret", NULL) == NULL);

    set_state(false, 0, 0);
    const int fourth = dial();
    assert(sign_in(fourth, "RFB 003.008\n", "secret") == 0);
    GIVE(fourth, 1);
    WAIT_FOR(session() != 0);
    assert(silent(fourth));
    advance(3100000);
    read_init(fourth, 1280, 720);
    set_state(true, MODE_WIDTH, MODE_HEIGHT);

    __atomic_store_n(&s_admits, false, __ATOMIC_SEQ_CST);
    expect_closed(fourth);
    expect_closed(dial());
    __atomic_store_n(&s_admits, true, __ATOMIC_SEQ_CST);

    const int fifth = view("RFB 003.008\n");
    assert(s_rpc.set_enabled(false, NULL) == NULL);
    expect_closed(fifth);
    assert(session() == 0);
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    const struct sockaddr_in address = {
        .sin_family = AF_INET, .sin_port = htons((uint16_t)vnc_test_port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(connect(fd, (const struct sockaddr *)&address, sizeof(address)) != 0);
    close(fd);

    assert(s_rpc.set_enabled(true, NULL) == NULL);
    close(view("RFB 003.008\n"));
    assert(s_rpc.set_password("", NULL) == NULL);
    jetkvm_vnc_state_t state;
    s_rpc.get_state(&state, NULL);
    assert(!state.enabled && !state.password_set && s_stored[0] == 0U);
}

static bool ready_after_asking(int fd)
{
    for (unsigned i = 0; i < 30U; ++i) {
        ask(fd, true);
        usleep(10000);
        if (s_callbacks.ready(s_callbacks.ctx)) {
            return true;
        }
    }
    return false;
}

static void test_stall(void)
{
    static const uint8_t large[CONFIG_WEBRTC_TRANSPORT_MAX_AU_BYTES];
    const int fd = view("RFB 003.008\n");
    ENCODINGS(fd, 50);
    WAIT_FOR(format_is(WEBRTC_VIEWER_FORMAT_H264));
    unsigned sent = 0;
    while (ready_after_asking(fd)) {
        assert(offer(large, sizeof(large), MODE_WIDTH, MODE_HEIGHT, false, sent == 0U));
        assert(++sent < 200U);
    }
    assert(sent > 1U && session() != 0);
    advance(10100000);
    WAIT_FOR(session() == 0);
    close(fd);
}

static int free_port(void)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t size = sizeof(address);
    assert(bind(fd, (const struct sockaddr *)&address, size) == 0);
    assert(getsockname(fd, (struct sockaddr *)&address, &size) == 0);
    close(fd);
    return ntohs(address.sin_port);
}

int main(void)
{
    vnc_test_port = free_port();
    assert(jetkvm_vnc_start("JetKVM (test)") == ESP_OK);
    test_settings();
    test_password();
    test_h264();
    test_jpeg();
    test_pixels();
    test_still_pixels();
    test_pixels_after_jpeg();
    test_input();
    test_stall();
    test_sessions();
    puts("VNC server: OK");
    fflush(stdout);
    _exit(0);
}
