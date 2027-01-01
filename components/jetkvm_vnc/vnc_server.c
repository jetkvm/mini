#include "vnc_server.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_vfs_eventfd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jetkvm_access.h"
#include "jetkvm_hid_input.h"
#include "lwip/sockets.h"
#include "rfb_auth.h"
#include "rfb_codec.h"
#include "rfb_keys.h"
#include "sdkconfig.h"
#include "vnc_frame.h"
#include "webrtc_viewer.h"

/* One viewer, and two connections that sign in. CONFIG_LWIP_MAX_SOCKETS
 * counts them. */
#define CONNECTIONS 3U
#define TASK_STACK_BYTES 6144U
#define TASK_PRIORITY 5U
#define TASK_CORE 0

#define INPUT_BYTES 512U
#define OUTPUT_BYTES 256U
#define NAME_BYTES 64U
#define CUT_TEXT_MAX_BYTES (1024U * 1024U)

#define SECOND_US 1000000LL
#define HANDSHAKE_TIMEOUT_US (60LL * SECOND_US)
#define FAILURE_DELAY_US (2LL * SECOND_US)
#define MODE_TIMEOUT_US (3LL * SECOND_US)
#define NO_SIGNAL_US (1LL * SECOND_US)
#define STALL_TIMEOUT_US (10LL * SECOND_US)
#define ACCESS_CHECK_US (1LL * SECOND_US)
#define LISTEN_RETRY_US (2LL * SECOND_US)
#define ACTIVE_POLL_MS 100
#define IDLE_POLL_MS 1000
#define INPUT_TRIES 20U

#define DEFAULT_WIDTH 1280U
#define DEFAULT_HEIGHT 720U
#define ABSOLUTE_MAX 32767U

#define SECURITY_VNC_AUTH 2U
#define LED_SCROLL 1U
#define LED_NUM 2U
#define LED_CAPS 4U
#define LED_UNKNOWN 0xffU

#define BUTTON_WHEEL_UP 0x08U
#define BUTTON_WHEEL_DOWN 0x10U
#define BUTTON_WHEEL_LEFT 0x20U
#define BUTTON_WHEEL_RIGHT 0x40U

enum {
    MESSAGE_SET_PIXEL_FORMAT = 0,
    MESSAGE_SET_ENCODINGS = 2,
    MESSAGE_UPDATE_REQUEST = 3,
    MESSAGE_KEY = 4,
    MESSAGE_POINTER = 5,
    MESSAGE_CUT_TEXT = 6,
    MESSAGE_CONTINUOUS_UPDATES = 150,
    MESSAGE_FENCE = 248,
    MESSAGE_QEMU = 255,
};

typedef enum {
    STATE_FREE = 0,
    STATE_VERSION,
    STATE_SECURITY,
    STATE_RESPONSE,
    STATE_CHECK,
    STATE_REFUSED,
    STATE_INIT,
    STATE_WAIT_MODE,
    STATE_RUNNING,
    /* Closes once its output is sent. */
    STATE_FINISHING,
} state_t;

typedef struct {
    int fd;
    state_t state;
    unsigned minor;
    int64_t deadline_us;
    int64_t progress_us;
    uint8_t challenge[RFB_CHALLENGE_BYTES];
    uint8_t response[RFB_CHALLENGE_BYTES];
    uint8_t input[INPUT_BYTES];
    size_t input_size;
    uint8_t output[OUTPUT_BYTES];
    size_t output_size;
    size_t output_sent;
} connection_t;

typedef struct {
    connection_t *connection;
    uint32_t session;
    webrtc_viewer_state_t state;
    uint16_t width;
    uint16_t height;
    int64_t signal_us;

    rfb_pixel_format_t format;
    rfb_encodings_t encodings;
    rfb_encodings_t new_encodings;
    size_t encodings_left;
    size_t skip;
    rfb_mode_t mode;
    bool requested;
    bool extended_key_sent;
    uint8_t leds_sent;
    vnc_placeholder_t placeholder;
    unsigned placeholder_tile;

    bool sending;
    vnc_update_t update;
    size_t update_sent;

    rfb_keyboard_t keyboard;
    jetkvm_hidrpc_event_t pointer;
    uint8_t buttons;
    /* The HID queue refused the last state. */
    bool keyboard_unsent;
    bool pointer_unsent;
} viewer_t;

static const char *TAG = "vnc";
static const char s_listen_error[] = "port 5900 cannot be opened";

static struct {
    SemaphoreHandle_t lock;
    StaticSemaphore_t lock_memory;
    bool enabled;
    bool disconnect;
    char password[RFB_PASSWORD_MAX + 1U];
    const char *error;
} s_config;

static struct {
    TaskHandle_t task;
    int wake_fd;
    int listener;
    char name[NAME_BYTES];
    int64_t listen_us;
    int64_t access_us;
    /* A wrong password delays the next check, on every connection. */
    int64_t check_us;
    connection_t connections[CONNECTIONS];
    viewer_t viewer;
} *s_server;

static void wake(void)
{
    const uint64_t one = 1;
    (void)write(s_server->wake_fd, &one, sizeof(one));
}

static void send_bytes(connection_t *connection, const void *data, size_t size)
{
    memcpy(connection->output + connection->output_size, data, size);
    connection->output_size += size;
}

static bool output_pending(const connection_t *connection)
{
    const viewer_t *viewer = &s_server->viewer;
    return connection->output_sent < connection->output_size ||
           (viewer->connection == connection && viewer->sending);
}

static void close_connection(connection_t *connection)
{
    viewer_t *viewer = &s_server->viewer;
    if (viewer->connection == connection) {
        webrtc_viewer_close(viewer->session);
        vnc_frame_close();
        memset(viewer, 0, sizeof(*viewer));
        ESP_LOGI(TAG, "viewer disconnected");
    }
    (void)close(connection->fd);
    memset(connection, 0, sizeof(*connection));
    connection->fd = -1;
}

static void finish_connection(connection_t *connection)
{
    connection->state = STATE_FINISHING;
    connection->deadline_us = esp_timer_get_time() + STALL_TIMEOUT_US;
}

static void consume(connection_t *connection, size_t size)
{
    connection->input_size -= size;
    memmove(connection->input, connection->input + size, connection->input_size);
}

static void begin_response(connection_t *connection)
{
    esp_fill_random(connection->challenge, sizeof(connection->challenge));
    send_bytes(connection, connection->challenge, sizeof(connection->challenge));
    connection->state = STATE_RESPONSE;
}

static void check_password(connection_t *connection, int64_t now)
{
    if (now < s_server->check_us) {
        return;
    }
    char password[RFB_PASSWORD_MAX + 1U];
    xSemaphoreTake(s_config.lock, portMAX_DELAY);
    memcpy(password, s_config.password, sizeof(password));
    xSemaphoreGive(s_config.lock);
    if (rfb_auth_check(password, connection->challenge, connection->response)) {
        send_bytes(connection, (const uint8_t[4]) {0}, 4);
        connection->state = STATE_INIT;
        connection->deadline_us = now + HANDSHAKE_TIMEOUT_US;
        return;
    }
    ESP_LOGW(TAG, "wrong password");
    s_server->check_us = now + FAILURE_DELAY_US;
    connection->state = STATE_REFUSED;
    connection->deadline_us = s_server->check_us;
}

static void refuse_password(connection_t *connection)
{
    static const char reason[] = "Wrong password";
    uint8_t number[4];
    rfb_put32(number, 1);
    send_bytes(connection, number, sizeof(number));
    if (connection->minor >= 8U) {
        rfb_put32(number, sizeof(reason) - 1U);
        send_bytes(connection, number, sizeof(number));
        send_bytes(connection, reason, sizeof(reason) - 1U);
    }
    finish_connection(connection);
}

static void send_server_init(connection_t *connection)
{
    const viewer_t *viewer = &s_server->viewer;
    uint8_t header[4U + RFB_PIXEL_FORMAT_BYTES + 4U];
    const size_t name_size = strlen(s_server->name);
    rfb_put16(header, viewer->width);
    rfb_put16(header + 2, viewer->height);
    rfb_put_pixel_format(header + 4, &rfb_server_pixel_format);
    rfb_put32(header + 4U + RFB_PIXEL_FORMAT_BYTES, (uint32_t)name_size);
    send_bytes(connection, header, sizeof(header));
    send_bytes(connection, s_server->name, name_size);
}

static void become_viewer(connection_t *connection, int64_t now)
{
    viewer_t *viewer = &s_server->viewer;
    if (viewer->connection != NULL) {
        close_connection(viewer->connection);
    }
    if (vnc_frame_open() != ESP_OK) {
        close_connection(connection);
        return;
    }
    uint32_t session;
    const esp_err_t error = webrtc_viewer_open(&session);
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "no session for the viewer: %s", esp_err_to_name(error));
        vnc_frame_close();
        close_connection(connection);
        return;
    }
    *viewer = (viewer_t) {
        .connection = connection,
        .session = session,
        .format = rfb_server_pixel_format,
        .mode = RFB_MODE_RAW,
        .leds_sent = LED_UNKNOWN,
        .signal_us = now,
        .pointer = {.type = JETKVM_HIDRPC_EVENT_ABS_MOUSE_REPORT},
    };
    vnc_frame_configure(viewer->mode, &viewer->format, false);
    webrtc_viewer_set_format(session, WEBRTC_VIEWER_FORMAT_PIXELS, 0);
    connection->state = STATE_WAIT_MODE;
    connection->deadline_us = now + MODE_TIMEOUT_US;
    ESP_LOGI(TAG, "viewer connected");
}

/* Returns false when the input holds no whole message of the handshake. */
static bool read_handshake(connection_t *connection, int64_t now)
{
    switch (connection->state) {
    case STATE_VERSION:
        if (connection->input_size < 12U) {
            return false;
        }
        connection->minor = rfb_parse_version(connection->input);
        consume(connection, 12);
        if (connection->minor == 0U) {
            close_connection(connection);
            return false;
        }
        if (connection->minor < 7U) {
            uint8_t type[4];
            rfb_put32(type, SECURITY_VNC_AUTH);
            send_bytes(connection, type, sizeof(type));
            begin_response(connection);
        } else {
            send_bytes(connection, (const uint8_t[2]) {1, SECURITY_VNC_AUTH}, 2);
            connection->state = STATE_SECURITY;
        }
        return true;
    case STATE_SECURITY:
        if (connection->input_size < 1U) {
            return false;
        }
        if (connection->input[0] != SECURITY_VNC_AUTH) {
            close_connection(connection);
            return false;
        }
        consume(connection, 1);
        begin_response(connection);
        return true;
    case STATE_RESPONSE:
        if (connection->input_size < RFB_CHALLENGE_BYTES) {
            return false;
        }
        memcpy(connection->response, connection->input, RFB_CHALLENGE_BYTES);
        consume(connection, RFB_CHALLENGE_BYTES);
        connection->state = STATE_CHECK;
        check_password(connection, now);
        return true;
    case STATE_INIT:
        if (connection->input_size < 1U) {
            return false;
        }
        consume(connection, 1);
        become_viewer(connection, now);
        return true;
    default:
        return false;
    }
}

static bool submit(const jetkvm_hidrpc_event_t *event)
{
    viewer_t *viewer = &s_server->viewer;
    for (unsigned attempt = 0; attempt < INPUT_TRIES; ++attempt) {
        const jetkvm_hid_input_submit_result_t result =
            jetkvm_hid_input_submit_event(viewer->state.hid_generation, event);
        if (result != JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL &&
            result != JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE) {
            return true;
        }
        vTaskDelay(1);
    }
    return false;
}

static bool submit_report(const rfb_key_report_t *report)
{
    jetkvm_hidrpc_event_t event = {
        .type = JETKVM_HIDRPC_EVENT_KEYBOARD_REPORT,
        .data.keyboard.modifier = report->modifier,
    };
    _Static_assert(sizeof(event.data.keyboard.keys) == sizeof(report->keys), "six keys");
    memcpy(event.data.keyboard.keys, report->keys, sizeof(report->keys));
    return submit(&event);
}

static void submit_reports(const rfb_key_report_t *reports, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        s_server->viewer.keyboard_unsent = !submit_report(&reports[i]);
    }
}

static void key_event(bool down, uint32_t keysym, uint32_t scancode)
{
    viewer_t *viewer = &s_server->viewer;
    rfb_key_report_t reports[RFB_KEY_REPORTS_MAX];
    size_t count;
    if (!rfb_keyboard_scancode(&viewer->keyboard, down, scancode, reports, &count)) {
        jetkvm_keyboard_led_state_t leds = {0};
        (void)jetkvm_hid_input_get_keyboard_led_state(&leds, NULL);
        count = rfb_keyboard_keysym(&viewer->keyboard, down, keysym,
                                    jetkvm_control_typing_layout(NULL, NULL),
                                    leds.caps_lock, reports);
    }
    submit_reports(reports, count);
}

static uint16_t absolute(uint16_t position, uint16_t size)
{
    if (size < 2U) {
        return 0;
    }
    const uint32_t inside = position < size ? position : size - 1U;
    return (uint16_t)(inside * ABSOLUTE_MAX / (size - 1U));
}

static void pointer_event(uint8_t mask, uint16_t x, uint16_t y)
{
    viewer_t *viewer = &s_server->viewer;
    const uint8_t buttons = (uint8_t)((mask & 1U) | (mask & 4U) >> 1 | (mask & 2U) << 1);
    const bool clicked = buttons != viewer->pointer.data.abs_mouse.buttons;
    viewer->pointer.data.abs_mouse.x = absolute(x, viewer->width);
    viewer->pointer.data.abs_mouse.y = absolute(y, viewer->height);
    viewer->pointer.data.abs_mouse.buttons = buttons;
    const uint8_t wheel = mask & (uint8_t)~viewer->buttons &
        (BUTTON_WHEEL_UP | BUTTON_WHEEL_DOWN | BUTTON_WHEEL_LEFT | BUTTON_WHEEL_RIGHT);
    viewer->buttons = mask;
    if (clicked || viewer->pointer_unsent || wheel != 0U) {
        viewer->pointer_unsent = !submit(&viewer->pointer);
    } else {
        (void)jetkvm_hid_input_submit_movement(viewer->state.hid_generation,
                                               &viewer->pointer);
    }
    if (wheel != 0U) {
        (void)submit(&(jetkvm_hidrpc_event_t) {
            .type = JETKVM_HIDRPC_EVENT_WHEEL_REPORT,
            .data.wheel = {
                .wheel_y = (int8_t)(((wheel & BUTTON_WHEEL_UP) != 0U) -
                                    ((wheel & BUTTON_WHEEL_DOWN) != 0U)),
                .wheel_x = (int8_t)(((wheel & BUTTON_WHEEL_RIGHT) != 0U) -
                                    ((wheel & BUTTON_WHEEL_LEFT) != 0U)),
            },
        });
    }
}

static void choose_mode(void)
{
    static const webrtc_viewer_format_t formats[] = {
        [RFB_MODE_H264] = WEBRTC_VIEWER_FORMAT_H264,
        [RFB_MODE_JPEG] = WEBRTC_VIEWER_FORMAT_JPEG,
        [RFB_MODE_ZRLE] = WEBRTC_VIEWER_FORMAT_PIXELS,
        [RFB_MODE_RAW] = WEBRTC_VIEWER_FORMAT_PIXELS,
    };
    viewer_t *viewer = &s_server->viewer;
    viewer->mode = rfb_choose_mode(&viewer->encodings, &viewer->format);
    viewer->placeholder = VNC_PLACEHOLDER_NONE;
    vnc_frame_configure(viewer->mode, &viewer->format, viewer->encodings.zrle);
    webrtc_viewer_set_format(viewer->session, formats[viewer->mode],
                             viewer->encodings.quality);
}

static size_t message_size(const uint8_t *input, size_t size)
{
    switch (input[0]) {
    case MESSAGE_SET_PIXEL_FORMAT:
        return 4U + RFB_PIXEL_FORMAT_BYTES;
    case MESSAGE_SET_ENCODINGS:
        return 4;
    case MESSAGE_UPDATE_REQUEST:
    case MESSAGE_CONTINUOUS_UPDATES:
        return 10;
    case MESSAGE_KEY:
    case MESSAGE_CUT_TEXT:
        return 8;
    case MESSAGE_POINTER:
        return 6;
    case MESSAGE_FENCE:
        return 9;
    case MESSAGE_QEMU:
        return size < 2U ? 2U : input[1] == 0U ? 12U : 0U;
    default:
        return 0;
    }
}

/* Returns false when the input holds no whole message. */
static bool read_message(connection_t *connection)
{
    viewer_t *viewer = &s_server->viewer;
    const uint8_t *input = connection->input;
    if (viewer->skip != 0U) {
        const size_t size = viewer->skip < connection->input_size ?
            viewer->skip : connection->input_size;
        viewer->skip -= size;
        consume(connection, size);
        return size != 0U;
    }
    if (viewer->encodings_left != 0U) {
        if (connection->input_size < 4U) {
            return false;
        }
        rfb_add_encoding(&viewer->new_encodings, (int32_t)rfb_get32(input));
        consume(connection, 4);
        if (--viewer->encodings_left == 0U) {
            viewer->encodings = viewer->new_encodings;
            choose_mode();
        }
        return true;
    }
    if (connection->input_size == 0U) {
        return false;
    }
    const size_t size = message_size(input, connection->input_size);
    if (size == 0U) {
        ESP_LOGW(TAG, "unknown message %u", input[0]);
        close_connection(connection);
        return false;
    }
    if (connection->input_size < size) {
        return false;
    }
    switch (input[0]) {
    case MESSAGE_SET_PIXEL_FORMAT:
        if (!rfb_parse_pixel_format(input + 4, &viewer->format)) {
            ESP_LOGW(TAG, "the pixel format is not supported");
            close_connection(connection);
            return false;
        }
        choose_mode();
        break;
    case MESSAGE_SET_ENCODINGS:
        viewer->encodings_left = rfb_get16(input + 2);
        memset(&viewer->new_encodings, 0, sizeof(viewer->new_encodings));
        if (viewer->encodings_left == 0U) {
            viewer->encodings = viewer->new_encodings;
            choose_mode();
        }
        break;
    case MESSAGE_UPDATE_REQUEST:
        viewer->requested = true;
        if (input[1] == 0U) {
            viewer->placeholder = VNC_PLACEHOLDER_NONE;
            vnc_frame_refresh();
        }
        break;
    case MESSAGE_KEY:
        key_event(input[1] != 0U, rfb_get32(input + 4), 0);
        break;
    case MESSAGE_POINTER:
        pointer_event(input[1], rfb_get16(input + 2), rfb_get16(input + 4));
        break;
    case MESSAGE_CUT_TEXT: {
        /* The extended clipboard sends the size as a negative number. */
        const int32_t length = (int32_t)rfb_get32(input + 4);
        viewer->skip = length < 0 ? 0U - (uint32_t)length : (uint32_t)length;
        if (viewer->skip > CUT_TEXT_MAX_BYTES) {
            close_connection(connection);
            return false;
        }
        break;
    }
    case MESSAGE_FENCE:
        viewer->skip = input[8];
        break;
    case MESSAGE_QEMU:
        key_event(rfb_get16(input + 2) != 0U, rfb_get32(input + 4), rfb_get32(input + 8));
        break;
    default:
        break;
    }
    consume(connection, size);
    return true;
}

static void process_input(connection_t *connection, int64_t now)
{
    bool more = true;
    while (more) {
        more = connection->state == STATE_RUNNING ? read_message(connection) :
                                                   read_handshake(connection, now);
    }
}

static void receive(connection_t *connection, int64_t now)
{
    const ssize_t size = recv(connection->fd, connection->input + connection->input_size,
                              sizeof(connection->input) - connection->input_size, 0);
    if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return;
    }
    if (size <= 0) {
        close_connection(connection);
        return;
    }
    connection->input_size += (size_t)size;
    process_input(connection, now);
}

/* Sends what the socket takes. Returns false when the connection broke. */
static bool send_some(connection_t *connection, const uint8_t *data, size_t size,
                      size_t *sent, int64_t now)
{
    while (*sent < size) {
        const ssize_t written = send(connection->fd, data + *sent, size - *sent, 0);
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            return true;
        }
        if (written <= 0) {
            return false;
        }
        *sent += (size_t)written;
        connection->progress_us = now;
    }
    return true;
}

static void flush(connection_t *connection, int64_t now)
{
    viewer_t *viewer = &s_server->viewer;
    if (!send_some(connection, connection->output, connection->output_size,
                   &connection->output_sent, now)) {
        close_connection(connection);
        return;
    }
    if (connection->output_sent < connection->output_size) {
        return;
    }
    connection->output_sent = 0;
    connection->output_size = 0;
    if (viewer->connection == connection && viewer->sending) {
        if (!send_some(connection, viewer->update.data, viewer->update.size,
                       &viewer->update_sent, now)) {
            close_connection(connection);
            return;
        }
        if (viewer->update_sent == viewer->update.size) {
            viewer->sending = false;
            vnc_frame_done();
        }
    }
    if (connection->state == STATE_FINISHING && !output_pending(connection)) {
        close_connection(connection);
    }
}

static uint8_t current_leds(void)
{
    jetkvm_keyboard_led_state_t leds;
    if (!jetkvm_hid_input_get_keyboard_led_state(&leds, NULL)) {
        return 0;
    }
    return (uint8_t)((leds.scroll_lock ? LED_SCROLL : 0U) | (leds.num_lock ? LED_NUM : 0U) |
                     (leds.caps_lock ? LED_CAPS : 0U));
}

static void send_pseudo(connection_t *connection, uint16_t width, uint16_t height,
                        int32_t encoding)
{
    uint8_t bytes[RFB_UPDATE_HEADER_BYTES + RFB_RECTANGLE_BYTES];
    rfb_put_rectangle(rfb_put_update(bytes, 1), 0, 0, width, height, encoding);
    send_bytes(connection, bytes, sizeof(bytes));
    s_server->viewer.requested = false;
}

static void start_update(connection_t *connection, int64_t now)
{
    viewer_t *viewer = &s_server->viewer;
    if (viewer->update.width != viewer->width || viewer->update.height != viewer->height) {
        if (!viewer->encodings.desktop_size) {
            ESP_LOGW(TAG, "the viewer cannot change its screen size");
            close_connection(connection);
            return;
        }
        viewer->width = viewer->update.width;
        viewer->height = viewer->update.height;
        send_pseudo(connection, viewer->width, viewer->height, RFB_ENCODING_DESKTOP_SIZE);
        return;
    }
    viewer->requested = false;
    vnc_frame_request(false);
    vnc_frame_sending();
    viewer->sending = true;
    viewer->update_sent = 0;
    connection->progress_us = now;
}

static void answer_request(connection_t *connection, int64_t now)
{
    viewer_t *viewer = &s_server->viewer;
    if (viewer->encodings.extended_key && !viewer->extended_key_sent) {
        viewer->extended_key_sent = true;
        send_pseudo(connection, 0, 0, RFB_ENCODING_EXTENDED_KEY);
        return;
    }
    const uint8_t leds = current_leds();
    if (viewer->encodings.led_state && leds != viewer->leds_sent) {
        viewer->leds_sent = leds;
        send_pseudo(connection, 0, 0, RFB_ENCODING_LED_STATE);
        send_bytes(connection, &leds, sizeof(leds));
        return;
    }
    const vnc_placeholder_t placeholder =
        now - viewer->signal_us >= NO_SIGNAL_US ? VNC_PLACEHOLDER_NO_SIGNAL :
        vnc_frame_unsupported() ? VNC_PLACEHOLDER_NEEDS_H264 : VNC_PLACEHOLDER_NONE;
    if (placeholder != viewer->placeholder) {
        viewer->placeholder = placeholder;
        viewer->placeholder_tile = 0;
    }
    if (!vnc_frame_take(&viewer->update) && placeholder != VNC_PLACEHOLDER_NONE &&
        viewer->placeholder_tile < vnc_frame_tiles(viewer->width, viewer->height)) {
        (void)vnc_frame_placeholder(placeholder, viewer->width, viewer->height,
                                    &viewer->placeholder_tile);
    }
    if (vnc_frame_take(&viewer->update)) {
        start_update(connection, now);
    }
}

static void update_viewer(int64_t now)
{
    viewer_t *viewer = &s_server->viewer;
    connection_t *const connection = viewer->connection;
    if (!webrtc_viewer_get_state(viewer->session, &viewer->state)) {
        ESP_LOGI(TAG, "another session took over");
        close_connection(connection);
        return;
    }
    if (viewer->state.mode_valid) {
        viewer->signal_us = now;
    }
    if (connection->state == STATE_WAIT_MODE) {
        if (!viewer->state.mode_valid && now < connection->deadline_us) {
            return;
        }
        viewer->width = viewer->state.mode_valid ? viewer->state.width : DEFAULT_WIDTH;
        viewer->height = viewer->state.mode_valid ? viewer->state.height : DEFAULT_HEIGHT;
        connection->state = STATE_RUNNING;
        send_server_init(connection);
        process_input(connection, now);
        if (viewer->connection == NULL) {
            return;
        }
    }
    if (viewer->keyboard_unsent) {
        viewer->keyboard_unsent = !submit_report(&viewer->keyboard.sent);
    }
    if (viewer->pointer_unsent) {
        viewer->pointer_unsent = !submit(&viewer->pointer);
    }
    if (viewer->requested && !output_pending(connection)) {
        answer_request(connection, now);
        if (viewer->connection == NULL) {
            return;
        }
    }
    vnc_frame_request(viewer->requested);
}

static void update_connection(connection_t *connection, int64_t now)
{
    switch (connection->state) {
    case STATE_FREE:
        return;
    case STATE_CHECK:
        check_password(connection, now);
        if (connection->state != STATE_CHECK) {
            process_input(connection, now);
        }
        break;
    case STATE_REFUSED:
        if (now >= connection->deadline_us) {
            refuse_password(connection);
        }
        break;
    case STATE_WAIT_MODE:
    case STATE_RUNNING:
        update_viewer(now);
        break;
    default:
        if (now >= connection->deadline_us) {
            close_connection(connection);
        }
        break;
    }
    if (connection->state != STATE_FREE && output_pending(connection)) {
        flush(connection, now);
        if (connection->state != STATE_FREE && output_pending(connection) &&
            now - connection->progress_us >= STALL_TIMEOUT_US) {
            ESP_LOGW(TAG, "the viewer stopped reading");
            close_connection(connection);
        }
    }
}

/* NULL when each connection is the viewer's or has passed the password. */
static connection_t *connection_to_use(void)
{
    connection_t *oldest = NULL;
    for (size_t i = 0; i < CONNECTIONS; ++i) {
        connection_t *connection = &s_server->connections[i];
        if (connection->state == STATE_FREE) {
            return connection;
        }
        if (connection != s_server->viewer.connection &&
            (oldest == NULL || connection->deadline_us < oldest->deadline_us)) {
            oldest = connection;
        }
    }
    close_connection(oldest);
    return oldest;
}

static void accept_connection(int64_t now)
{
    const int fd = accept(s_server->listener, NULL, NULL);
    if (fd < 0) {
        return;
    }
    const int flags = fcntl(fd, F_GETFL, 0);
    if (!jetkvm_access_admits_socket(fd) || flags < 0 ||
        fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        (void)close(fd);
        return;
    }
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &(int) {1}, sizeof(int));
    (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &(int) {1}, sizeof(int));
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &(int) {2}, sizeof(int));
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &(int) {1}, sizeof(int));
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &(int) {3}, sizeof(int));
    connection_t *const connection = connection_to_use();
    connection->fd = fd;
    connection->state = STATE_VERSION;
    connection->deadline_us = now + HANDSHAKE_TIMEOUT_US;
    connection->progress_us = now;
    send_bytes(connection, "RFB 003.008\n", 12);
}

static int open_listener(void)
{
#if CONFIG_LWIP_IPV6
    const struct sockaddr_in6 address = {
        .sin6_family = AF_INET6,
        .sin6_port = htons(VNC_PORT),
        .sin6_addr = in6addr_any,
    };
    const int fd = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
#else
    const struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(VNC_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#endif
    if (fd < 0) {
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int) {1}, sizeof(int));
    if (bind(fd, (const struct sockaddr *)&address, sizeof(address)) != 0 ||
        listen(fd, (int)CONNECTIONS) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static void apply_configuration(int64_t now)
{
    xSemaphoreTake(s_config.lock, portMAX_DELAY);
    const bool enabled = s_config.enabled;
    const bool disconnect = s_config.disconnect;
    s_config.disconnect = false;
    xSemaphoreGive(s_config.lock);
    if (!enabled && s_server->listener >= 0) {
        (void)close(s_server->listener);
        s_server->listener = -1;
        s_server->listen_us = 0;
        ESP_LOGI(TAG, "stopped");
    }
    for (size_t i = 0; disconnect && i < CONNECTIONS; ++i) {
        if (s_server->connections[i].state != STATE_FREE) {
            close_connection(&s_server->connections[i]);
        }
    }
    if (enabled && s_server->listener < 0 && now >= s_server->listen_us) {
        s_server->listener = open_listener();
        s_server->listen_us = now + LISTEN_RETRY_US;
        const bool listening = s_server->listener >= 0;
        xSemaphoreTake(s_config.lock, portMAX_DELAY);
        s_config.error = listening ? NULL : s_listen_error;
        xSemaphoreGive(s_config.lock);
        if (listening) {
            ESP_LOGI(TAG, "listening on port %d", VNC_PORT);
        } else {
            ESP_LOGE(TAG, "port %d: %s", VNC_PORT, strerror(errno));
        }
    }
}

static void check_access(int64_t now)
{
    if (now < s_server->access_us) {
        return;
    }
    s_server->access_us = now + ACCESS_CHECK_US;
    for (size_t i = 0; i < CONNECTIONS; ++i) {
        connection_t *connection = &s_server->connections[i];
        if (connection->state != STATE_FREE && !jetkvm_access_admits_socket(connection->fd)) {
            close_connection(connection);
        }
    }
}

static void server_task(void *argument)
{
    (void)argument;
    while (true) {
        fd_set readable;
        fd_set writable;
        FD_ZERO(&readable);
        FD_ZERO(&writable);
        FD_SET(s_server->wake_fd, &readable);
        int highest = s_server->wake_fd;
        if (s_server->listener >= 0) {
            FD_SET(s_server->listener, &readable);
            highest = s_server->listener > highest ? s_server->listener : highest;
        }
        bool connected = false;
        for (size_t i = 0; i < CONNECTIONS; ++i) {
            const connection_t *connection = &s_server->connections[i];
            if (connection->state == STATE_FREE) {
                continue;
            }
            connected = true;
            highest = connection->fd > highest ? connection->fd : highest;
            if (connection->input_size < sizeof(connection->input)) {
                FD_SET(connection->fd, &readable);
            }
            if (output_pending(connection)) {
                FD_SET(connection->fd, &writable);
            }
        }
        struct timeval timeout = {
            .tv_sec = connected ? 0 : IDLE_POLL_MS / 1000,
            .tv_usec = connected ? ACTIVE_POLL_MS * 1000 : 0,
        };
        if (select(highest + 1, &readable, &writable, NULL, &timeout) < 0) {
            FD_ZERO(&readable);
            vTaskDelay(1);
        }
        const int64_t now = esp_timer_get_time();
        if (FD_ISSET(s_server->wake_fd, &readable)) {
            uint64_t count;
            (void)read(s_server->wake_fd, &count, sizeof(count));
        }
        for (size_t i = 0; i < CONNECTIONS; ++i) {
            connection_t *connection = &s_server->connections[i];
            if (connection->state != STATE_FREE && FD_ISSET(connection->fd, &readable)) {
                receive(connection, now);
            }
        }
        const bool accepting = s_server->listener >= 0 &&
                               FD_ISSET(s_server->listener, &readable);
        apply_configuration(now);
        check_access(now);
        if (accepting && s_server->listener >= 0) {
            accept_connection(now);
        }
        for (size_t i = 0; i < CONNECTIONS; ++i) {
            update_connection(&s_server->connections[i], now);
        }
    }
}

void vnc_server_configure(bool enabled, const char *password)
{
    xSemaphoreTake(s_config.lock, portMAX_DELAY);
    if (!enabled || strcmp(password, s_config.password) != 0) {
        s_config.disconnect = true;
    }
    s_config.enabled = enabled;
    strlcpy(s_config.password, password, sizeof(s_config.password));
    if (!enabled) {
        s_config.error = NULL;
    }
    xSemaphoreGive(s_config.lock);
    wake();
}

const char *vnc_server_error(void)
{
    xSemaphoreTake(s_config.lock, portMAX_DELAY);
    const char *error = s_config.error;
    xSemaphoreGive(s_config.lock);
    return error;
}

esp_err_t vnc_server_start(const char *name)
{
    s_config.lock = xSemaphoreCreateMutexStatic(&s_config.lock_memory);
    const esp_vfs_eventfd_config_t eventfd_config = {.max_fds = 1};
    const esp_err_t error = esp_vfs_eventfd_register(&eventfd_config);
    if (error != ESP_OK && error != ESP_ERR_INVALID_STATE) {
        return error;
    }
    s_server = heap_caps_calloc(1, sizeof(*s_server), MALLOC_CAP_SPIRAM);
    if (s_server == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_server->listener = -1;
    for (size_t i = 0; i < CONNECTIONS; ++i) {
        s_server->connections[i].fd = -1;
    }
    strlcpy(s_server->name, name, sizeof(s_server->name));
    s_server->wake_fd = eventfd(0, 0);
    if (s_server->wake_fd < 0) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t frame_error = vnc_frame_init(wake);
    if (frame_error != ESP_OK) {
        return frame_error;
    }
    return xTaskCreatePinnedToCoreWithCaps(server_task, "vnc", TASK_STACK_BYTES, NULL,
                                           TASK_PRIORITY, &s_server->task, TASK_CORE,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS ?
           ESP_OK : ESP_ERR_NO_MEM;
}
