/*
 * Access point mode on the Mini's screen, with the production screens and the
 * production button code: Menu > Access Point is the third entry of the
 * Wi-Fi board's menu, a held bottom button on it asks for the other state,
 * the Access Point page is a home screen, and every line of the page fits
 * beside the button strip at each edge with the widest name and password.
 * The Ethernet board has neither the entry nor the page.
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
#include "jetkvm_screen_orientation.h"
#include "jetkvm_screen_regulatory.h"
#include "screens.h"
#include "ui.h"
#include "vars.h"

#define BUTTON_BACK 0U
#define BUTTON_DOWN 1U
/* What the screens keep clear beside the strip (STRIP_CLEAR of
 * jetkvm_screen_buttons.c). */
#define STRIP_CLEAR 34

static int s_failures;

static void expect(bool condition, const char *what)
{
    if (!condition) {
        ++s_failures;
        fprintf(stderr, "Access Point: %s\n", what);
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
    expect(focused(entry), "two taps down do not reach Access Point");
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

/* One label of the page: its text is not cut short and it is on the page. */
static void expect_fits(lv_obj_t *label, lv_obj_t *page, unsigned degrees)
{
    const char *text = lv_label_get_text(label);
    lv_area_t box, inside;
    lv_obj_get_coords(label, &box);
    lv_obj_get_content_coords(page, &inside);
    int32_t width = lv_text_get_width(text, (uint32_t)strlen(text),
                                      lv_obj_get_style_text_font(label, LV_PART_MAIN), 0);
    if (width > lv_area_get_width(&box) || box.x1 < inside.x1 || box.x2 > inside.x2 ||
        box.y1 < inside.y1 || box.y2 > inside.y2) {
        ++s_failures;
        fprintf(stderr,
                "Access Point: \"%s\" does not fit the page at %u degrees (text %d px, label "
                "%d,%d to %d,%d, page %d,%d to %d,%d)\n",
                text, degrees, (int)width, (int)box.x1, (int)box.y1, (int)box.x2, (int)box.y2,
                (int)inside.x1, (int)inside.y1, (int)inside.x2, (int)inside.y2);
    }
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
    lv_obj_t *screen = jetkvm_screen_access_point_screen();

#if JETKVM_BOARD_WIFI
    ui_set_rpc_handler(rpc);
    lv_obj_t *label = lv_obj_get_child(entry, 0);

    /* Mode off: a tap on the entry steps on and a short press does nothing;
     * the hold asks once to turn the mode on. */
    open_menu_at_entry(entry);
    expect(strcmp(lv_label_get_text(label), "Access Point: Off") == 0,
           "the entry does not read Access Point: Off while the mode is off");
    s_calls = 0;
    host_ui_hold(BUTTON_DOWN, JETKVM_SCREEN_BUTTON_ACCEPT_HOLD_MS / 2U);
    expect(s_calls == 0, "a short press on the entry called the device");
    open_menu_at_entry(entry);
    host_ui_hold(BUTTON_DOWN, JETKVM_SCREEN_BUTTON_ACCEPT_HOLD_MS + 300U);
    expect(s_calls == 1 && strcmp(s_method, "setWifiAccessPoint") == 0 &&
               strcmp(s_params, "{\"enabled\":true}") == 0,
           "the hold on the entry did not ask once for setWifiAccessPoint with enabled true");
    expect(lv_screen_active() == objects.menu_screen, "the hold left the menu before the mode is on");

    /* The state reports the mode: the first such state says that the mode
     * turned on, later ones do not. The entry reads On, and the hold on it
     * asks to turn the mode off. */
    expect(jetkvm_screen_access_point_apply(true, false, "JetKVM_A1B2C3", "kq7n-x4pd-9hue", "", 0),
           "the first state with the mode on does not report the turn-on");
    expect(!jetkvm_screen_access_point_apply(true, true, "JetKVM_A1B2C3", "kq7n-x4pd-9hue",
                                             "192.168.4.1", 1),
           "a later state with the mode on reports a turn-on again");
    expect(strcmp(lv_label_get_text(label), "Access Point: On") == 0,
           "the entry does not read Access Point: On while the mode is on");
    open_menu_at_entry(entry);
    s_calls = 0;
    host_ui_hold(BUTTON_DOWN, JETKVM_SCREEN_BUTTON_ACCEPT_HOLD_MS + 300U);
    expect(s_calls == 1 && strcmp(s_method, "setWifiAccessPoint") == 0 &&
               strcmp(s_params, "{\"enabled\":false}") == 0,
           "the hold on the entry did not ask once for setWifiAccessPoint with enabled false");

    /* The page is the home screen while the mode is on: each button opens
     * the menu from it, and Back on the menu returns to it. */
    set_var_main_screen("access_point_screen");
    for (unsigned button = BUTTON_BACK; button <= BUTTON_DOWN; ++button) {
        lv_screen_load(screen);
        host_ui_tap(button);
        expect(lv_screen_active() == objects.menu_screen, "a tap on the page does not open the menu");
        host_ui_tap(BUTTON_BACK);
        expect(lv_screen_active() == screen, "Back on the menu does not return to the page");
    }

    /* With the widest name and password, every line is on the page and
     * whole, and the page keeps clear of the strip at each edge. The
     * alphabets are those of the device name (hex digits of the MAC) and of
     * wifi_access_point.c. */
    lv_obj_t *page = lv_obj_get_child(screen, 0);
    lv_obj_t *ssid_value = lv_obj_get_child(lv_obj_get_child(page, 1), 1);
    const lv_font_t *font = lv_obj_get_style_text_font(ssid_value, LV_PART_MAIN);
    char hex = widest(font, "0123456789ABCDEF");
    char letter = widest(font, "abcdefghjknpqrstuvxyz23456789");
    char ssid[16], password[16];
    snprintf(ssid, sizeof(ssid), "JetKVM_%c%c%c%c%c%c", hex, hex, hex, hex, hex, hex);
    snprintf(password, sizeof(password), "%c%c%c%c-%c%c%c%c-%c%c%c%c", letter, letter, letter,
             letter, letter, letter, letter, letter, letter, letter, letter, letter);
    static const uint16_t turns[] = {0, 90, 180, 270, 0};
    /* The status texts by length: starting, none, one, the most. */
    static const struct {
        bool active;
        unsigned stations;
    } states[] = {{false, 0}, {true, 0}, {true, 1}, {true, 4}};
    for (size_t i = 0; i < sizeof(turns) / sizeof(turns[0]); ++i) {
        jetkvm_screen_buttons_set_rotation(turns[i]);
        lv_screen_load(screen);
        for (size_t s = 0; s < sizeof(states) / sizeof(states[0]); ++s) {
            (void)jetkvm_screen_access_point_apply(true, states[s].active, ssid, password,
                                                   "192.168.4.1", states[s].stations);
            lv_obj_update_layout(screen);
            uint32_t lines = 0;
            for (uint32_t child = 0; child < lv_obj_get_child_count(page); ++child) {
                lv_obj_t *item = lv_obj_get_child(page, (int32_t)child);
                if (lv_obj_check_type(item, &lv_label_class)) {
                    expect_fits(item, page, turns[i]);
                    ++lines;
                    continue;
                }
                for (uint32_t part = 0; part < lv_obj_get_child_count(item); ++part) {
                    expect_fits(lv_obj_get_child(item, (int32_t)part), page, turns[i]);
                    ++lines;
                }
            }
            /* The title, three titles with their values, and the status. */
            expect(lines == 8, "the page does not have its eight lines");
        }
        lv_area_t box;
        lv_obj_get_coords(page, &box);
        jetkvm_screen_edge_t edge = jetkvm_screen_pillar_edge(turns[i]);
        bool clear = edge == JETKVM_SCREEN_EDGE_RIGHT    ? box.x2 <= 239 - STRIP_CLEAR
                     : edge == JETKVM_SCREEN_EDGE_LEFT   ? box.x1 >= STRIP_CLEAR
                     : edge == JETKVM_SCREEN_EDGE_TOP    ? box.y1 >= STRIP_CLEAR
                                                         : box.y2 <= 239 - STRIP_CLEAR;
        if (!clear) {
            ++s_failures;
            fprintf(stderr, "Access Point: the page is under the button strip at %u degrees\n",
                    (unsigned)turns[i]);
        }
    }

    /* Mode off: the entry reads Off again. */
    expect(!jetkvm_screen_access_point_apply(false, false, "", "", "", 0),
           "a state with the mode off reports a turn-on");
    expect(strcmp(lv_label_get_text(label), "Access Point: Off") == 0,
           "the entry does not read Access Point: Off after the mode went off");
#else
    expect(entry == NULL && screen == NULL, "the Ethernet board has an Access Point entry or page");
    expect(!jetkvm_screen_access_point_apply(true, true, "JetKVM_A1B2C3", "kq7n-x4pd-9hue",
                                             "192.168.4.1", 1),
           "the Ethernet board reports that access point mode turned on");
#endif

    if (s_failures != 0) {
        return 1;
    }
    puts(JETKVM_BOARD_WIFI
             ? "Access Point: third menu entry, hold asks for the other state, home screen, "
               "every line fits at each strip edge: PASS"
             : "Access Point: no entry and no page on the Ethernet board: PASS");
    return 0;
}
