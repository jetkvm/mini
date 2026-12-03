#include "jetkvm_screen_access_point.h"

#include <stddef.h>
#include <string.h>

#include "jetkvm_board_config.h"
#include "jetkvm_screen_regulatory.h"
#include "ui/fonts.h"
#include "ui/screens.h"
#include "ui/styles.h"
#include "ui/ui.h"

static lv_obj_t *s_entry, *s_row, *s_qr_area;

#if JETKVM_BOARD_WIFI
static lv_obj_t *s_entry_label, *s_password, *s_qr_tile, *s_qr;
static bool s_enabled;
static uint8_t s_stations;
static char s_qr_text[JETKVM_SCREEN_ACCESS_POINT_QR_TEXT_CAPACITY];
#define COLOR_ICON 0x808080
/* The text for the device's own name and password is 45 bytes, which the QR
 * code library puts in a version 4 symbol of 33 modules. At 4 px a module is
 * about 0.5 mm on the panel. */
#define QR_SIZE (33 * 4)
/* The light margin that a reader needs around the symbol: 4 modules. */
#define QR_MARGIN (4 * 4)
/* The blue of the no-network screen's second line. */
#define COLOR_MODE 0x4f8cff

static void clicked(lv_event_t *event)
{
    (void)event;
    ui_call_rpc_handler("setWifiAccessPoint",
                        s_enabled ? "{\"enabled\":false}" : "{\"enabled\":true}");
}

static void entry_init(void)
{
    s_entry = lv_button_create(lv_obj_get_parent(objects.menu_btn_network));
    lv_obj_set_size(s_entry, LV_PCT(100), 50);
    lv_obj_remove_flag(s_entry, LV_OBJ_FLAG_SNAPPABLE);
    add_style_menu_button(s_entry);
    lv_obj_add_event_cb(s_entry, clicked, LV_EVENT_CLICKED, NULL);
    s_entry_label = lv_label_create(s_entry);
    add_style_menu_button_label(s_entry_label);
    /* As "USB Debugging: Off": the generated 20 px face does not fit beside
     * a vertical button strip. */
    lv_obj_set_style_text_font(s_entry_label, &ui_font_font_book18, LV_PART_MAIN);
    lv_label_set_text(s_entry_label, "Hotspot Mode: Off");
    /* Below Regulatory, so the steps to the regulatory page stay as the
     * user documentation gives them. */
    lv_obj_move_to_index(s_entry, lv_obj_get_index(jetkvm_screen_regulatory_entry()) + 1);
}

static lv_obj_t *plain(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return obj;
}

/* The home screen's Wi-Fi row again, with a padlock in the place of the
 * Wi-Fi icon and the password in the place of the network name. The symbol
 * font has no padlock, so two shapes draw it: a shackle and a body. */
static void row_init(void)
{
    s_row = plain(lv_obj_get_parent(objects.home_info_mac_addr), 0, 0, 0, 0);
    lv_obj_set_size(s_row, LV_PCT(98), 17);
    lv_obj_set_flex_flow(s_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    /* The Wi-Fi icon is wider than the padlock, so the padlock is set in and
     * its gap is wider: the password starts below the network name. */
    lv_obj_set_style_pad_column(s_row, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_left(s_row, 3, LV_PART_MAIN);
    lv_obj_add_flag(s_row, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *padlock = plain(s_row, 0, 0, 12, 14);
    lv_obj_t *shackle = plain(padlock, 2, 0, 8, 10);
    lv_obj_set_style_radius(shackle, 4, LV_PART_MAIN);
    lv_obj_set_style_border_width(shackle, 2, LV_PART_MAIN);
    lv_obj_set_style_border_color(shackle, lv_color_hex(COLOR_ICON), LV_PART_MAIN);
    lv_obj_t *body = plain(padlock, 0, 6, 12, 8);
    lv_obj_set_style_radius(body, 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(body, lv_color_hex(COLOR_ICON), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(body, LV_OPA_COVER, LV_PART_MAIN);

    s_password = lv_label_create(s_row);
    lv_obj_set_width(s_password, 0);
    lv_obj_set_height(s_password, 17);
    lv_obj_set_flex_grow(s_password, 1);
    lv_label_set_long_mode(s_password, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_password, &ui_font_font_book16, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_password, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_label_set_text(s_password, "");
}

/* The tile is the largest square that the area holds, up to the symbol with
 * its whole margin: the area is lower when the button strip is at the top or
 * the bottom. */
static void qr_area_resized(lv_event_t *event)
{
    (void)event;
    const int32_t side = LV_MIN(LV_MIN(lv_obj_get_content_width(s_qr_area),
                                       lv_obj_get_content_height(s_qr_area)),
                                QR_SIZE + 2 * QR_MARGIN);
    lv_obj_set_size(s_qr_tile, side, side);
}

/* A reader needs dark modules on a light ground, so the code is on a white
 * tile. */
static void qr_init(void)
{
    s_qr_area = plain(lv_obj_get_parent(objects.home_info_container), 0, 0, 0, 0);
    lv_obj_set_width(s_qr_area, LV_PCT(100));
    lv_obj_set_flex_grow(s_qr_area, 1);
    lv_obj_add_flag(s_qr_area, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_qr_area, qr_area_resized, LV_EVENT_SIZE_CHANGED, NULL);

    s_qr_tile = plain(s_qr_area, 0, 0, QR_SIZE, QR_SIZE);
    lv_obj_center(s_qr_tile);
    lv_obj_set_style_radius(s_qr_tile, 6, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_qr_tile, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_qr_tile, LV_OPA_COVER, LV_PART_MAIN);

    s_qr = lv_qrcode_create(s_qr_tile);
    lv_qrcode_set_size(s_qr, QR_SIZE);
    lv_obj_center(s_qr);
}

static char *qr_append(char *at, const char *end, const char *text, bool escape)
{
    for (; *text != '\0' && at + 2 < end; ++text) {
        if (escape && strchr("\\;,:\"", *text) != NULL) {
            *at++ = '\\';
        }
        *at++ = *text;
    }
    *at = '\0';
    return at;
}

static void qr_update(const char *ssid, const char *password)
{
    char text[sizeof(s_qr_text)];
    jetkvm_screen_access_point_qr_text(ssid, password, text);
    if (strcmp(text, s_qr_text) == 0) {
        return;
    }
    if (lv_qrcode_update(s_qr, text, (uint32_t)strlen(text)) == LV_RESULT_OK) {
        memcpy(s_qr_text, text, sizeof(s_qr_text));
    }
}
#endif /* JETKVM_BOARD_WIFI */

void jetkvm_screen_access_point_qr_text(const char *ssid, const char *password,
                                        char text[JETKVM_SCREEN_ACCESS_POINT_QR_TEXT_CAPACITY])
{
    text[0] = '\0';
#if JETKVM_BOARD_WIFI
    const char *end = text + JETKVM_SCREEN_ACCESS_POINT_QR_TEXT_CAPACITY;
    char *at = qr_append(text, end, "WIFI:T:WPA;S:", false);
    at = qr_append(at, end, ssid, true);
    at = qr_append(at, end, ";P:", false);
    at = qr_append(at, end, password, true);
    (void)qr_append(at, end, ";;", false);
#else
    (void)ssid;
    (void)password;
#endif
}

void jetkvm_screen_access_point_init(void)
{
#if JETKVM_BOARD_WIFI
    if (s_entry != NULL) {
        return;
    }
    row_init();
    qr_init();
    entry_init();
#endif
}

bool jetkvm_screen_access_point_apply(bool enabled, const char *ssid, const char *password,
                                      uint8_t stations)
{
#if JETKVM_BOARD_WIFI
    if (s_entry == NULL) {
        return false;
    }
    const bool turned_on = enabled && !s_enabled;
    if (enabled != s_enabled) {
        s_enabled = enabled;
        lv_label_set_text(s_entry_label, enabled ? "Hotspot Mode: On" : "Hotspot Mode: Off");
    }
    const bool shown = enabled && password != NULL && password[0] != '\0';
    if (shown && strcmp(lv_label_get_text(s_password), password) != 0) {
        lv_label_set_text(s_password, password);
    }
    if (shown) {
        qr_update(ssid != NULL ? ssid : "", password);
    }
    /* The code has done its work when a device joins: the user needs the
     * address next. */
    if (!shown || stations > s_stations) {
        jetkvm_screen_access_point_qr_show(false);
    }
    s_stations = shown ? stations : 0;
    if (shown == lv_obj_has_flag(s_row, LV_OBJ_FLAG_HIDDEN)) {
        /* The header's right side names the mode. The cloud is out of reach
         * from the access point's network, so its icon goes; the caller sets
         * the icon and the session count again after the mode. */
        if (shown) {
            lv_obj_remove_flag(s_row, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(objects.cloud_status_icon, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(objects.cloud_status_label, "Hotspot");
            lv_obj_set_style_text_color(objects.cloud_status_label, lv_color_hex(COLOR_MODE),
                                        LV_PART_MAIN);
        } else {
            lv_obj_add_flag(s_row, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_local_style_prop(objects.cloud_status_label, LV_STYLE_TEXT_COLOR,
                                           LV_PART_MAIN);
        }
    }
    return turned_on;
#else
    (void)enabled;
    (void)ssid;
    (void)password;
    (void)stations;
    return false;
#endif
}

bool jetkvm_screen_access_point_runs(void)
{
    return s_row != NULL && !lv_obj_has_flag(s_row, LV_OBJ_FLAG_HIDDEN);
}

void jetkvm_screen_access_point_qr_show(bool shown)
{
    if (shown == jetkvm_screen_access_point_qr_shown() ||
        (shown && !jetkvm_screen_access_point_runs())) {
        return;
    }
    lv_obj_t *rows[] = {objects.home_info_container, objects.divider,
                        objects.home_status_container};
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        lv_obj_set_flag(rows[i], LV_OBJ_FLAG_HIDDEN, shown);
    }
    lv_obj_set_flag(s_qr_area, LV_OBJ_FLAG_HIDDEN, !shown);
}

bool jetkvm_screen_access_point_qr_shown(void)
{
    return s_qr_area != NULL && !lv_obj_has_flag(s_qr_area, LV_OBJ_FLAG_HIDDEN);
}

lv_obj_t *jetkvm_screen_access_point_entry(void)
{
    return s_entry;
}

lv_obj_t *jetkvm_screen_access_point_password_row(void)
{
    return s_row;
}

lv_obj_t *jetkvm_screen_access_point_qr_area(void)
{
    return s_qr_area;
}
