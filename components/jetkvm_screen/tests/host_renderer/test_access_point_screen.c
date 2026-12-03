/*
 * Access point mode on the Mini's screen, with the production screens and the
 * production button code: Menu > Hotspot Mode is the third entry of the
 * Wi-Fi board's menu, a held bottom button on it asks for the other state,
 * and the home screen names the mode in its header and shows the password in
 * a row below the Wi-Fi row, whole and clear of the other lines, beside the
 * button strip at each edge. While the access point runs, the strip reads QR
 * beside the bottom button, which puts the QR code of the access point in the
 * place of the home screen's rows; the top button puts the rows back, and so
 * does a device that joins. The Ethernet board has neither the entry nor the
 * row nor the code.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <lvgl.h>

#include "host_ui.h"
#include "jetkvm_board_config.h"
#include "jetkvm_screen_access_point.h"
#include "jetkvm_screen_button.h"
#include "jetkvm_screen_buttons.h"
#include "jetkvm_screen_home_address.h"
#include "jetkvm_screen_orientation.h"
#include "jetkvm_screen_regulatory.h"
#include "screens.h"
#include "ui.h"

#define BUTTON_BACK 0U
#define BUTTON_DOWN 1U
/* A QR code module on the panel, and the least light margin around the
 * symbol that phone cameras read reliably (the standard asks for 4). */
#define QR_MODULE 4
#define QR_LEAST_MARGIN (2 * QR_MODULE)
/* The least space between the logo and the name of the mode in the header:
 * with less, the name reads as a part of the logo. */
#define HEADER_GAP 24

static int s_failures;

static void expect(bool condition, const char *what)
{
    if (!condition) {
        ++s_failures;
        fprintf(stderr, "Hotspot Mode: %s\n", what);
    }
}

#if JETKVM_BOARD_WIFI
static unsigned s_calls;
static char s_method[40], s_params[40];

static void rpc(const char *method, const char *params)
{
    ++s_calls;
    snprintf(s_method, sizeof(s_method), "%s", method);
    snprintf(s_params, sizeof(s_params), "%s", params != NULL ? params : "");
}

static bool focused(lv_obj_t *entry)
{
    return lv_obj_has_state(entry, LV_STATE_FOCUSED);
}

/* The menu with the highlight on the entry: two taps down from Set up Wi-Fi.
 * The menu is opened from the home screen, because only a menu that opens
 * puts the highlight on its first entry. */
static void open_menu_at_entry(lv_obj_t *entry)
{
    loadScreen(SCREEN_ID_HOME_SCREEN);
    loadScreen(SCREEN_ID_MENU_SCREEN);
    lv_obj_update_layout(objects.menu_screen);
    expect(focused(objects.menu_btn_network), "the menu does not start at Set up Wi-Fi");
    host_ui_tap(BUTTON_DOWN);
    expect(focused(jetkvm_screen_regulatory_entry()),
           "one tap down does not reach Regulatory, so the steps to that page changed");
    host_ui_tap(BUTTON_DOWN);
    expect(focused(entry), "two taps down do not reach Hotspot Mode");
}

/* The character of `set` that is widest in `font`. */
static char widest(const lv_font_t *font, const char *set)
{
    char wide = set[0];
    for (const char *c = set; *c != '\0'; ++c) {
        if (lv_font_get_glyph_width(font, (uint32_t)*c, 0) >
            lv_font_get_glyph_width(font, (uint32_t)wide, 0)) {
            wide = *c;
        }
    }
    return wide;
}

static bool hidden(lv_obj_t *obj)
{
    return lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *shown_label(lv_obj_t *parent, const char *text)
{
    for (uint32_t i = 0; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *child = lv_obj_get_child(parent, i);
        if (hidden(child)) {
            continue;
        }
        if (lv_obj_check_type(child, &lv_label_class) &&
            strcmp(lv_label_get_text(child), text) == 0) {
            return child;
        }
        lv_obj_t *found = shown_label(child, text);
        if (found != NULL) {
            return found;
        }
    }
    return NULL;
}

/* The strip is on the top layer. */
static lv_obj_t *qr_mark(void)
{
    return shown_label(lv_layer_top(), "QR");
}

static bool home_shows(bool code)
{
    return lv_screen_active() == objects.home_screen &&
           hidden(jetkvm_screen_access_point_qr_area()) != code &&
           hidden(objects.home_info_container) == code && hidden(objects.divider) == code &&
           hidden(objects.home_status_container) == code;
}

/* A pixel of the symbol's image: one bit a pixel behind a palette of two
 * colors of 4 bytes, where a set bit is the dark color. */
static bool dark(const lv_draw_buf_t *image, int32_t x, int32_t y)
{
    const uint8_t *row = image->data + 8 + (size_t)y * image->header.stride;
    return (row[x / 8] >> (7 - x % 8) & 1U) != 0U;
}

/* The first row of a symbol is 7 dark modules, then a light one. */
static void expect_code(lv_obj_t *code, const char *text, const char *what)
{
    lv_obj_t *reference = lv_qrcode_create(lv_layer_sys());
    lv_qrcode_set_size(reference, lv_obj_get_width(code));
    bool same = lv_qrcode_update(reference, text, (uint32_t)strlen(text)) == LV_RESULT_OK;
    const lv_draw_buf_t *have = lv_canvas_get_draw_buf(code);
    const lv_draw_buf_t *want = lv_canvas_get_draw_buf(reference);
    same = same && have->data_size == want->data_size &&
           memcmp(have->data, want->data, want->data_size) == 0;
    for (int32_t x = 0; x <= 7 * QR_MODULE; ++x) {
        same = same && dark(have, x, 0) == (x < 7 * QR_MODULE);
    }
    lv_obj_delete(reference);
    expect(same, what);
}
#endif

int main(void)
{
    if (!host_ui_start()) {
        fprintf(stderr, "cannot create LVGL display\n");
        return 1;
    }
    host_ui_start_buttons();
    lv_obj_t *entry = jetkvm_screen_access_point_entry();
    lv_obj_t *row = jetkvm_screen_access_point_password_row();

#if JETKVM_BOARD_WIFI
    ui_set_rpc_handler(rpc);
    lv_obj_t *label = lv_obj_get_child(entry, 0);

    /* Mode off: a short press on the entry does nothing; the hold asks once
     * to turn the mode on, and the menu stays until the mode is on. */
    open_menu_at_entry(entry);
    expect(strcmp(lv_label_get_text(label), "Hotspot Mode: Off") == 0,
           "the entry does not read Hotspot Mode: Off while the mode is off");
    s_calls = 0;
    host_ui_hold(BUTTON_DOWN, JETKVM_SCREEN_BUTTON_ACCEPT_HOLD_MS / 2U);
    expect(s_calls == 0, "a short press on the entry called the device");
    open_menu_at_entry(entry);
    host_ui_hold(BUTTON_DOWN, JETKVM_SCREEN_BUTTON_ACCEPT_HOLD_MS + 300U);
    expect(s_calls == 1 && strcmp(s_method, "setWifiAccessPoint") == 0 &&
               strcmp(s_params, "{\"enabled\":true}") == 0,
           "the hold on the entry did not ask once for setWifiAccessPoint with enabled true");
    expect(lv_screen_active() == objects.menu_screen, "the hold left the menu before the mode is on");

    loadScreen(SCREEN_ID_HOME_SCREEN);
    expect(qr_mark() == NULL, "the strip reads QR while no access point runs");
    host_ui_tap(BUTTON_DOWN);
    expect(lv_screen_active() == objects.menu_screen,
           "the bottom button does not open the menu while no access point runs");

    /* The mode is on and its access point starts: the first such state says
     * that the mode turned on, later ones do not. The entry reads On, and
     * the home screen has no password yet. */
    expect(hidden(row), "the home screen shows the password row while the mode is off");
    expect(jetkvm_screen_access_point_apply(true, NULL, NULL, 0),
           "the first state with the mode on does not report the turn-on");
    expect(!jetkvm_screen_access_point_apply(true, NULL, NULL, 0),
           "a later state with the mode on reports a turn-on again");
    expect(strcmp(lv_label_get_text(label), "Hotspot Mode: On") == 0,
           "the entry does not read Hotspot Mode: On while the mode is on");
    expect(hidden(row), "the home screen shows the password row before the access point runs");

    /* The hold on the entry asks to turn the mode off. */
    open_menu_at_entry(entry);
    s_calls = 0;
    host_ui_hold(BUTTON_DOWN, JETKVM_SCREEN_BUTTON_ACCEPT_HOLD_MS + 300U);
    expect(s_calls == 1 && strcmp(s_method, "setWifiAccessPoint") == 0 &&
               strcmp(s_params, "{\"enabled\":false}") == 0,
           "the hold on the entry did not ask once for setWifiAccessPoint with enabled false");

    /* The access point runs: the home screen has the password in a row
     * below the Wi-Fi row. With the widest name and password, the password
     * is whole, the row is between the Wi-Fi row and the divider, and the
     * USB and HDMI rows are still on the screen, at each strip edge. The
     * alphabets are those of the device name (hex digits of the MAC) and of
     * wifi_access_point.c. */
    const lv_color_t session_color =
        lv_obj_get_style_text_color(objects.cloud_status_label, LV_PART_MAIN);
    lv_obj_t *password = lv_obj_get_child(row, 1);
    const lv_font_t *font = lv_obj_get_style_text_font(password, LV_PART_MAIN);
    char hex = widest(font, "0123456789ABCDEF");
    char letter = widest(font, "abcdefghjknpqrstuvxyz23456789");
    char ssid[16], text[16];
    snprintf(ssid, sizeof(ssid), "JetKVM_%c%c%c%c%c%c", hex, hex, hex, hex, hex, hex);
    snprintf(text, sizeof(text), "%c%c%c%c-%c%c%c%c-%c%c%c%c", letter, letter, letter, letter,
             letter, letter, letter, letter, letter, letter, letter, letter);
    jetkvm_screen_home_address_set("192.168.4.1");
    lv_obj_t *wifi_row = host_ui_wifi_row(ssid, 0x22c55e);
    expect(!jetkvm_screen_access_point_apply(true, ssid, text, 0),
           "a state with the access point running reports a turn-on");
    expect(!hidden(row), "the home screen does not show the password row while the access point runs");
    expect(strcmp(lv_label_get_text(objects.cloud_status_label), "Hotspot") == 0 &&
               hidden(objects.cloud_status_icon),
           "the header does not name the mode in the place of the cloud state");
    expect(!lv_color_eq(lv_obj_get_style_text_color(objects.cloud_status_label, LV_PART_MAIN),
                        session_color),
           "the name of the mode has the color of the session count");
    static const uint16_t turns[] = {0, 90, 180, 270, 0};
    for (size_t i = 0; i < sizeof(turns) / sizeof(turns[0]); ++i) {
        jetkvm_screen_buttons_set_rotation(turns[i]);
        loadScreen(SCREEN_ID_HOME_SCREEN);
        lv_obj_update_layout(objects.home_screen);
        /* The entry's text is whole in the menu, which this turn also lays
         * out again. */
        lv_area_t entry_box, entry_inside;
        lv_obj_update_layout(objects.menu_screen);
        lv_obj_get_coords(label, &entry_box);
        lv_obj_get_content_coords(entry, &entry_inside);
        const char *entry_text = lv_label_get_text(label);
        int32_t entry_width = lv_text_get_width(entry_text, (uint32_t)strlen(entry_text),
                                                lv_obj_get_style_text_font(label, LV_PART_MAIN), 0);
        if (entry_width > lv_area_get_width(&entry_box) || entry_box.x1 < entry_inside.x1 ||
            entry_box.x2 > entry_inside.x2) {
            ++s_failures;
            fprintf(stderr,
                    "Hotspot Mode: \"%s\" does not fit its entry at %u degrees (text %d px, label "
                    "x %d to %d, entry x %d to %d)\n",
                    entry_text, (unsigned)turns[i], (int)entry_width, (int)entry_box.x1,
                    (int)entry_box.x2, (int)entry_inside.x1, (int)entry_inside.x2);
        }
        lv_area_t box, above, below, last, inside;
        lv_obj_get_coords(password, &box);
        lv_obj_get_coords(wifi_row, &above);
        lv_obj_get_coords(objects.divider, &below);
        lv_obj_get_coords(objects.home_status_container, &last);
        lv_obj_get_content_coords(objects.home_screen, &inside);
        int32_t width = lv_text_get_width(text, (uint32_t)strlen(text), font, 0);
        lv_area_t line, logo, mode;
        lv_obj_get_coords(row, &line);
        /* The name of the mode is whole, beside the logo and on the screen. */
        lv_obj_get_coords(objects.home_header_logo, &logo);
        lv_obj_get_coords(objects.cloud_status_label, &mode);
        int32_t mode_width = lv_text_get_width(
            "Hotspot", 7U, lv_obj_get_style_text_font(objects.cloud_status_label, LV_PART_MAIN), 0);
        if (mode_width > lv_area_get_width(&mode) || mode.x1 < logo.x2 + HEADER_GAP ||
            mode.x2 > inside.x2) {
            ++s_failures;
            fprintf(stderr,
                    "Hotspot Mode: the name of the mode does not fit the header at %u degrees "
                    "(text %d px, label x %d to %d, logo to %d, screen to %d)\n",
                    (unsigned)turns[i], (int)mode_width, (int)mode.x1, (int)mode.x2, (int)logo.x2,
                    (int)inside.x2);
        }
        if (width > lv_area_get_width(&box) || line.y1 <= above.y2 || line.y2 >= below.y1 ||
            line.x1 < inside.x1 || line.x2 > inside.x2 || last.y2 > inside.y2) {
            ++s_failures;
            fprintf(stderr,
                    "Hotspot Mode: the password row does not fit the home screen at %u degrees "
                    "(text %d px in %d px; row y %d to %d, Wi-Fi row to %d, divider from %d; "
                    "USB and HDMI rows to %d, screen to %d)\n",
                    (unsigned)turns[i], (int)width, (int)lv_area_get_width(&box), (int)line.y1,
                    (int)line.y2, (int)above.y2, (int)below.y1, (int)last.y2, (int)inside.y2);
        }
    }

    jetkvm_screen_buttons_set_access_point(jetkvm_screen_access_point_runs());
    loadScreen(SCREEN_ID_HOME_SCREEN);
    lv_obj_t *area = jetkvm_screen_access_point_qr_area();
    lv_obj_t *tile = lv_obj_get_child(area, 0);
    lv_obj_t *code = lv_obj_get_child(tile, 0);
    expect(home_shows(false), "the home screen shows the QR code before a button opened it");
    expect(qr_mark() != NULL, "the strip does not read QR while the access point runs");
    host_ui_tap(BUTTON_BACK);
    expect(lv_screen_active() == objects.menu_screen,
           "the top button does not open the menu while the access point runs");
    loadScreen(SCREEN_ID_HOME_SCREEN);
    host_ui_tap(BUTTON_DOWN);
    expect(home_shows(true), "the bottom button does not open the QR code");
    expect(qr_mark() == NULL && shown_label(lv_layer_top(), "Menu") == NULL,
           "the strip keeps the marks of the home screen beside the QR code");
    host_ui_tap(BUTTON_DOWN);
    expect(home_shows(true), "the bottom button acts on the QR code");
    host_ui_tap(BUTTON_BACK);
    expect(home_shows(false), "the top button does not close the QR code");

    char wifi[JETKVM_SCREEN_ACCESS_POINT_QR_TEXT_CAPACITY];
    snprintf(wifi, sizeof(wifi), "WIFI:T:WPA;S:%s;P:%s;;", ssid, text);
    expect_code(code, wifi, "the QR code is not the symbol of the name and the password at 4 px a module");
    jetkvm_screen_access_point_qr_text("Mini;1 \"A\"", "a:b,c\\d", wifi);
    expect(strcmp(wifi, "WIFI:T:WPA;S:Mini\\;1 \\\"A\\\";P:a\\:b\\,c\\\\d;;") == 0,
           "the text of the QR code does not escape the special characters of a name and a password");

    /* The strip's part of the panel, as jetkvm_screen_buttons.c has it: 26 px
     * wide, from 52 px along the button edge. */
    host_ui_tap(BUTTON_DOWN);
    for (size_t i = 0; i < sizeof(turns) / sizeof(turns[0]); ++i) {
        jetkvm_screen_buttons_set_rotation(turns[i]);
        lv_obj_update_layout(objects.home_screen);
        lv_area_t box, symbol, header, inside;
        lv_obj_get_coords(tile, &box);
        lv_obj_get_coords(code, &symbol);
        lv_obj_get_coords(objects.home_header_container, &header);
        lv_obj_get_content_coords(objects.home_screen, &inside);
        const jetkvm_screen_rect_t pillar = jetkvm_screen_pillar_rect(turns[i], 0, 52, 26, 188);
        const bool clear = box.x2 < pillar.x || box.x1 >= pillar.x + pillar.w ||
                           box.y2 < pillar.y || box.y1 >= pillar.y + pillar.h;
        if (!home_shows(true) || lv_area_get_width(&symbol) != 33 * QR_MODULE ||
            lv_area_get_height(&symbol) != 33 * QR_MODULE ||
            symbol.x1 - box.x1 < QR_LEAST_MARGIN || box.x2 - symbol.x2 < QR_LEAST_MARGIN ||
            symbol.y1 - box.y1 < QR_LEAST_MARGIN || box.y2 - symbol.y2 < QR_LEAST_MARGIN ||
            box.y1 <= header.y2 || box.x1 < inside.x1 || box.x2 > inside.x2 ||
            box.y2 > inside.y2 || !clear) {
            ++s_failures;
            fprintf(stderr,
                    "Hotspot Mode: the QR code does not fit the home screen at %u degrees (tile "
                    "x %d to %d, y %d to %d; symbol x %d to %d, y %d to %d; header to %d; screen "
                    "x %d to %d, to y %d; strip x %d, y %d, %d x %d)\n",
                    (unsigned)turns[i], (int)box.x1, (int)box.x2, (int)box.y1, (int)box.y2,
                    (int)symbol.x1, (int)symbol.x2, (int)symbol.y1, (int)symbol.y2, (int)header.y2,
                    (int)inside.x1, (int)inside.x2, (int)inside.y2, pillar.x, pillar.y, pillar.w,
                    pillar.h);
        }
    }

    static const struct {
        uint8_t stations;
        bool code;
        const char *what;
    } joins[] = {
        {0, true, "the QR code closed while no device has joined"},
        {1, false, "the QR code stays on the home screen after a device joined"},
        {1, true, "the QR code does not open again while a device is joined"},
        {1, true, "the QR code closed without one more device"},
        {0, true, "the QR code closed when a device left"},
        {1, false, "the QR code stays on the home screen after a device joined again"},
    };
    jetkvm_screen_buttons_set_rotation(0);
    for (size_t i = 0; i < sizeof(joins) / sizeof(joins[0]); ++i) {
        if (!home_shows(true)) {
            host_ui_tap(BUTTON_DOWN);
        }
        (void)jetkvm_screen_access_point_apply(true, ssid, text, joins[i].stations);
        jetkvm_screen_buttons_set_access_point(jetkvm_screen_access_point_runs());
        expect(home_shows(joins[i].code), joins[i].what);
        expect((qr_mark() == NULL) == joins[i].code,
               "the strip does not follow the QR code that a joined device closed");
    }
    host_ui_tap(BUTTON_DOWN);

    expect(!jetkvm_screen_access_point_apply(true, NULL, NULL, 0),
           "a state with the access point stopped reports a turn-on");
    jetkvm_screen_buttons_set_access_point(jetkvm_screen_access_point_runs());
    expect(home_shows(false), "the QR code stays on the home screen after the access point stopped");
    expect(qr_mark() == NULL, "the strip reads QR after the access point stopped");
    host_ui_tap(BUTTON_DOWN);
    expect(lv_screen_active() == objects.menu_screen,
           "the bottom button does not open the menu after the access point stopped");
    (void)jetkvm_screen_access_point_apply(true, ssid, text, 0);

    /* Mode off: the row goes and the entry reads Off again. */
    expect(!jetkvm_screen_access_point_apply(false, ssid, text, 0),
           "a state with the mode off reports a turn-on");
    expect(hidden(row), "the password row stays on the home screen after the mode went off");
    expect(lv_color_eq(lv_obj_get_style_text_color(objects.cloud_status_label, LV_PART_MAIN),
                       session_color),
           "the session count keeps the color of the mode's name after the mode went off");
    expect(strcmp(lv_label_get_text(label), "Hotspot Mode: Off") == 0,
           "the entry does not read Hotspot Mode: Off after the mode went off");
#else
    expect(entry == NULL && row == NULL,
           "the Ethernet board has a Hotspot Mode entry or a password row");
    expect(!jetkvm_screen_access_point_apply(true, "JetKVM_A1B2C3", "kq7n-x4pd-9hue", 0),
           "the Ethernet board reports that access point mode turned on");
    expect(jetkvm_screen_access_point_qr_area() == NULL && !jetkvm_screen_access_point_runs(),
           "the Ethernet board has a QR code of an access point");
#endif

    if (s_failures != 0) {
        return 1;
    }
    puts(JETKVM_BOARD_WIFI
             ? "Hotspot Mode: third menu entry, hold asks for the other state, its name in the "
               "header and the password row of the home screen fit at each strip edge, and the "
               "bottom button opens the QR code of the name and the password, which fits at each "
               "strip edge: PASS"
             : "Hotspot Mode: no entry, no password row and no QR code on the Ethernet board: PASS");
    return 0;
}
