#include "jetkvm_screen_access_point.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "jetkvm_board_config.h"
#include "jetkvm_screen_regulatory.h"
#include "ui/fonts.h"
#include "ui/screens.h"
#include "ui/styles.h"
#include "ui/ui.h"

static lv_obj_t *s_entry, *s_screen;

#if JETKVM_BOARD_WIFI
LV_FONT_DECLARE(ui_font_font_bold20);

static lv_obj_t *s_entry_label, *s_ssid, *s_password, *s_address, *s_status;
static bool s_enabled;
#define COLOR_DIM 0x94a3b8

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
    lv_label_set_text(s_entry_label, "Access Point: Off");
    /* Below Regulatory, so the steps to the regulatory page stay as the
     * user documentation gives them. */
    lv_obj_move_to_index(s_entry, lv_obj_get_index(jetkvm_screen_regulatory_entry()) + 1);
}

/* A transparent container without padding, as the generated pages use. */
static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_set_style_pad_left(obj, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_top(obj, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_right(obj, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(obj, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(obj, 0, LV_PART_MAIN);
    lv_obj_set_style_border_width(obj, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(obj, 0, LV_PART_MAIN);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

static lv_obj_t *dim_line(lv_obj_t *parent, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    add_style_label_font16(label);
    lv_obj_set_style_text_color(label, lv_color_hex(COLOR_DIM), LV_PART_MAIN);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_label_set_text(label, text);
    return label;
}

/* A dim title and, below it, its value in bold on one line. */
static lv_obj_t *field(lv_obj_t *parent, const char *title)
{
    lv_obj_t *group = box(parent);
    lv_obj_set_size(group, LV_PCT(100), LV_SIZE_CONTENT);
    add_style_flex_column_start(group);
    lv_obj_set_style_pad_row(group, 0, LV_PART_MAIN);
    (void)dim_line(group, title);
    lv_obj_t *value = lv_label_create(group);
    add_style_info_content_label(value);
    lv_obj_set_style_text_font(value, &ui_font_font_bold20, LV_PART_MAIN);
    lv_obj_set_width(value, LV_PCT(100));
    lv_label_set_long_mode(value, LV_LABEL_LONG_DOT);
    lv_label_set_text(value, "");
    return value;
}

static void screen_init(void)
{
    s_screen = lv_obj_create(NULL);
    lv_obj_set_size(s_screen, 240, 240);
    add_style_flex_screen_menu(s_screen);

    lv_obj_t *page = box(s_screen);
    lv_obj_set_size(page, LV_PCT(100), LV_PCT(100));
    add_style_flex_start(page);
    lv_obj_set_style_pad_row(page, 4, LV_PART_MAIN);

    lv_obj_t *title = lv_label_create(page);
    add_style_header_link(title);
    lv_label_set_text(title, "Access Point");

    s_ssid = field(page, "Wi-Fi name");
    s_password = field(page, "Password");
    s_address = field(page, "Open in a browser");
    s_status = dim_line(page, "");
}
#endif /* JETKVM_BOARD_WIFI */

void jetkvm_screen_access_point_init(void)
{
#if JETKVM_BOARD_WIFI
    if (s_screen != NULL) {
        return;
    }
    screen_init();
    entry_init();
#endif
}

bool jetkvm_screen_access_point_apply(bool enabled, bool active, const char *ssid,
                                      const char *password, const char *address,
                                      unsigned stations)
{
#if JETKVM_BOARD_WIFI
    if (s_screen == NULL) {
        return false;
    }
    const bool turned_on = enabled && !s_enabled;
    if (enabled != s_enabled) {
        s_enabled = enabled;
        lv_label_set_text(s_entry_label, enabled ? "Access Point: On" : "Access Point: Off");
    }
    if (!enabled) {
        return false;
    }
    char status[32];
    if (!active) {
        (void)snprintf(status, sizeof(status), "Starting...");
    } else if (stations == 0U) {
        (void)snprintf(status, sizeof(status), "No device connected");
    } else {
        (void)snprintf(status, sizeof(status), "%u device%s connected", stations,
                       stations == 1U ? "" : "s");
    }
    const struct {
        lv_obj_t *label;
        const char *text;
    } lines[] = {
        {s_ssid, ssid != NULL ? ssid : ""},
        {s_password, password != NULL ? password : ""},
        /* The address exists once the access point runs. */
        {s_address, address != NULL && address[0] != '\0' ? address : "-"},
        {s_status, status},
    };
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        if (strcmp(lv_label_get_text(lines[i].label), lines[i].text) != 0) {
            lv_label_set_text(lines[i].label, lines[i].text);
        }
    }
    return turned_on;
#else
    (void)enabled;
    (void)active;
    (void)ssid;
    (void)password;
    (void)address;
    (void)stations;
    return false;
#endif
}

lv_obj_t *jetkvm_screen_access_point_entry(void)
{
    return s_entry;
}

lv_obj_t *jetkvm_screen_access_point_screen(void)
{
    return s_screen;
}
