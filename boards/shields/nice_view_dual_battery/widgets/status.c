/*
 *
 * Copyright (c) 2025 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 *
 */

#include <zephyr/kernel.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#include <zmk/battery.h>
#include <zmk/display.h>
#include "status.h"
#include "icons.h"
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/usb.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/keymap.h>

#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_FETCHING)
#include <zmk/split/central.h>
#endif

static sys_slist_t widgets = SYS_SLIST_STATIC_INIT(&widgets);

struct output_status_state {
    struct zmk_endpoint_instance selected_endpoint;
    int active_profile_index;
    bool active_profile_connected;
    bool active_profile_bonded;
    bool profiles_connected[NICEVIEW_PROFILE_COUNT];
    bool profiles_bonded[NICEVIEW_PROFILE_COUNT];
};

struct layer_status_state {
    zmk_keymap_layer_index_t index;
    const char *label;
};

struct peripheral_battery_status_state {
    uint8_t level;
};

/*
 * Layout (screen coordinates, 68 x 160; see README for a picture):
 *   y   0..29   L and R battery bars
 *   y  32..115  picture
 *   y 119..135  connection icon + profiles 1-5
 *   y 143..     layer name
 * The top canvas shows rows 0..67, the middle canvas 68..135, the bottom canvas 136..159.
 * The picture crosses from the top canvas into the middle one, so both draw their part of it.
 */
#define MIDDLE_CANVAS_Y 68

#define BAR_X 13
#define BAR_W 53 // battery outline width, the nub adds 2 px on the right
#define BAR_H 13
#define BAR_FILL_MAX (BAR_W - 4)
#define RIGHT_BATTERY_Y 17

// Time to charge an empty 110 mAh battery (301230) at the nice!nano's 100 mA, including the slower
// last part. The keyboard cannot tell when the battery is really full.
#define FULL_CHARGE_MINUTES 120

#define ART_Y 32

#define CONN_Y (119 - MIDDLE_CANVAS_Y)
#define PROFILE_X 13
#define PROFILE_W 11
#define PROFILE_H 17

static bool icon_pixel(const struct icon *icon, int col, int row) {
    const int stride = (icon->w + 7) / 8;
    return icon->data[row * stride + col / 8] & (0x80 >> (col % 8));
}

// Draws a 1-bit picture, one rectangle per horizontal run of pixels. Rows outside the canvas are
// skipped, so a picture may cross from one canvas into the next.
static void draw_icon(lv_obj_t *canvas, lv_coord_t x, lv_coord_t y, const struct icon *icon,
                      const lv_draw_rect_dsc_t *dsc) {
    for (int row = 0; row < icon->h; row++) {
        if (y + row < 0 || y + row >= CANVAS_SIZE) {
            continue;
        }
        int col = 0;
        while (col < icon->w) {
            const int start = col;
            while (col < icon->w && icon_pixel(icon, col, row)) {
                col++;
            }
            if (col > start) {
                lv_canvas_draw_rect(canvas, x + start, y + row, col - start, 1, dsc);
            } else {
                col++;
            }
        }
    }
}

// Draws the label and an empty battery. The callers draw what goes inside it.
static void draw_battery_outline(lv_obj_t *canvas, lv_coord_t y, const char *label) {
    lv_draw_label_dsc_t label_dsc;
    init_label_dsc(&label_dsc, LVGL_FOREGROUND, &lv_font_montserrat_14, LV_TEXT_ALIGN_LEFT);
    lv_draw_rect_dsc_t rect_black_dsc;
    init_rect_dsc(&rect_black_dsc, LVGL_BACKGROUND);
    lv_draw_rect_dsc_t rect_white_dsc;
    init_rect_dsc(&rect_white_dsc, LVGL_FOREGROUND);

    lv_canvas_draw_text(canvas, 0, y - 2, BAR_X, &label_dsc, label);

    // Battery outline + nub
    lv_canvas_draw_rect(canvas, BAR_X, y, BAR_W, BAR_H, &rect_white_dsc);
    lv_canvas_draw_rect(canvas, BAR_X + 1, y + 1, BAR_W - 2, BAR_H - 2, &rect_black_dsc);
    lv_canvas_draw_rect(canvas, BAR_X + BAR_W, y + 4, 2, BAR_H - 8, &rect_white_dsc);
}

static void draw_battery_level(lv_obj_t *canvas, lv_coord_t y, uint8_t level) {
    lv_draw_rect_dsc_t rect_white_dsc;
    init_rect_dsc(&rect_white_dsc, LVGL_FOREGROUND);

    const int fill = MAX((MIN(level, 100) * BAR_FILL_MAX + 50) / 100, 1);
    lv_canvas_draw_rect(canvas, BAR_X + 2, y + 2, fill, BAR_H - 4, &rect_white_dsc);
}

static void draw_battery_off(lv_obj_t *canvas, lv_coord_t y) {
    lv_draw_label_dsc_t label_dsc;
    init_label_dsc(&label_dsc, LVGL_FOREGROUND, &lv_font_montserrat_12, LV_TEXT_ALIGN_CENTER);
    lv_canvas_draw_text(canvas, BAR_X, y - 1, BAR_W, &label_dsc, "OFF");
}

// Bolt + time on USB power as hours:minutes, centered in the battery. The bolt becomes a check mark
// after FULL_CHARGE_MINUTES.
static void draw_battery_charging(lv_obj_t *canvas, lv_coord_t y, uint32_t minutes) {
    lv_draw_label_dsc_t label_dsc;
    init_label_dsc(&label_dsc, LVGL_FOREGROUND, &lv_font_montserrat_12, LV_TEXT_ALIGN_LEFT);
    lv_draw_rect_dsc_t rect_white_dsc;
    init_rect_dsc(&rect_white_dsc, LVGL_FOREGROUND);

    const struct icon *icon = minutes >= FULL_CHARGE_MINUTES ? &icon_check : &icon_bolt;
    minutes = MIN(minutes, 99 * 60 + 59); // the widest time that fits
    char text[8];
    snprintf(text, sizeof(text), "%u:%02u", (unsigned int)(minutes / 60),
             (unsigned int)(minutes % 60));

    const lv_coord_t text_w =
        lv_txt_get_width(text, strlen(text), &lv_font_montserrat_12, 0, LV_TEXT_FLAG_NONE);
    const lv_coord_t text_offset = icon->w + 2;
    const lv_coord_t x = BAR_X + (BAR_W - text_offset - text_w) / 2;
    draw_icon(canvas, x, y + 2, icon, &rect_white_dsc);
    lv_canvas_draw_text(canvas, x + text_offset, y - 1, text_w + 1, &label_dsc, text);
}

static void draw_top(lv_obj_t *widget, lv_color_t cbuf[], const struct status_state *state) {
    lv_obj_t *canvas = lv_obj_get_child(widget, 0);

    lv_draw_rect_dsc_t rect_black_dsc;
    init_rect_dsc(&rect_black_dsc, LVGL_BACKGROUND);
    lv_draw_rect_dsc_t rect_white_dsc;
    init_rect_dsc(&rect_white_dsc, LVGL_FOREGROUND);

    // Fill background
    lv_canvas_draw_rect(canvas, 0, 0, CANVAS_SIZE, CANVAS_SIZE, &rect_black_dsc);

    // Left (this) half. On USB power the charger raises the battery voltage, so the level ZMK
    // calculates from it is too high. Show the time on USB power instead.
    draw_battery_outline(canvas, 0, "L");
    if (state->charging) {
        draw_battery_charging(canvas, 0, state->charging_minutes);
    } else {
        draw_battery_level(canvas, 0, state->battery);
    }

    // Right half: ZMK reports 0 while it is disconnected (or has not reported yet).
    // Its charging state is not sent to the central, so no bolt.
    draw_battery_outline(canvas, RIGHT_BATTERY_Y, "R");
    if (state->peripheral_battery > 0) {
        draw_battery_level(canvas, RIGHT_BATTERY_Y, state->peripheral_battery);
    } else {
        draw_battery_off(canvas, RIGHT_BATTERY_Y);
    }

    draw_icon(canvas, (CANVAS_SIZE - icon_art.w) / 2, ART_Y, &icon_art, &rect_white_dsc);

    // Rotate canvas
    rotate_canvas(canvas, cbuf);
}

static void draw_middle(lv_obj_t *widget, lv_color_t cbuf[], const struct status_state *state) {
    lv_obj_t *canvas = lv_obj_get_child(widget, 1);

    lv_draw_rect_dsc_t rect_black_dsc;
    init_rect_dsc(&rect_black_dsc, LVGL_BACKGROUND);
    lv_draw_rect_dsc_t rect_white_dsc;
    init_rect_dsc(&rect_white_dsc, LVGL_FOREGROUND);
    lv_draw_label_dsc_t label_dsc;
    init_label_dsc(&label_dsc, LVGL_FOREGROUND, &lv_font_montserrat_12, LV_TEXT_ALIGN_CENTER);
    lv_draw_label_dsc_t label_inv;
    init_label_dsc(&label_inv, LVGL_BACKGROUND, &lv_font_montserrat_12, LV_TEXT_ALIGN_CENTER);

    // Fill background
    lv_canvas_draw_rect(canvas, 0, 0, CANVAS_SIZE, CANVAS_SIZE, &rect_black_dsc);

    draw_icon(canvas, (CANVAS_SIZE - icon_art.w) / 2, ART_Y - MIDDLE_CANVAS_Y, &icon_art,
              &rect_white_dsc);

    // Connection icon. ZMK only selects USB when it is ready to send, so USB always counts as
    // connected.
    const struct icon *conn;
    if (state->selected_endpoint.transport == ZMK_TRANSPORT_USB) {
        conn = &icon_usb;
    } else if (state->active_profile_connected) {
        conn = &icon_bluetooth;
    } else if (state->active_profile_bonded) {
        conn = &icon_cross; // paired, but the host is not connected
    } else {
        conn = &icon_plus; // empty profile: advertising, waiting to be paired
    }
    draw_icon(canvas, 0, CONN_Y, conn, &rect_white_dsc);

    // Profiles 1-5. Active = filled, paired = outlined, empty = number only.
    for (int i = 0; i < NICEVIEW_PROFILE_COUNT; i++) {
        const lv_coord_t x = PROFILE_X + i * PROFILE_W;
        const bool selected = i == state->active_profile_index;

        if (selected || state->profiles_bonded[i]) {
            lv_canvas_draw_rect(canvas, x, CONN_Y, PROFILE_W, PROFILE_H, &rect_white_dsc);
        }
        if (!selected && state->profiles_bonded[i]) {
            lv_canvas_draw_rect(canvas, x + 1, CONN_Y + 1, PROFILE_W - 2, PROFILE_H - 2,
                                &rect_black_dsc);
        }

        char num[4];
        snprintf(num, sizeof(num), "%d", i + 1);
        lv_canvas_draw_text(canvas, x, CONN_Y + 1, PROFILE_W, selected ? &label_inv : &label_dsc,
                            num);
    }

    // Rotate canvas
    rotate_canvas(canvas, cbuf);
}

static void draw_bottom(lv_obj_t *widget, lv_color_t cbuf[], const struct status_state *state) {
    lv_obj_t *canvas = lv_obj_get_child(widget, 2);

    lv_draw_rect_dsc_t rect_black_dsc;
    init_rect_dsc(&rect_black_dsc, LVGL_BACKGROUND);

    // Fill background
    lv_canvas_draw_rect(canvas, 0, 0, CANVAS_SIZE, CANVAS_SIZE, &rect_black_dsc);

    // Draw layer
    char text[12] = {};
    const char *name = state->layer_label;
    if (name == NULL || strlen(name) == 0) {
        snprintf(text, sizeof(text), "LAYER %i", state->layer_index);
        name = text;
    }

    // Only 24 rows of this canvas are on screen, so use the largest font that fits on one line.
    const lv_font_t *const fonts[] = {&lv_font_montserrat_18, &lv_font_montserrat_16,
                                      &lv_font_montserrat_12};
    int f = 0;
    while (f < ARRAY_SIZE(fonts) - 1 &&
           lv_txt_get_width(name, strlen(name), fonts[f], 0, LV_TEXT_FLAG_NONE) > CANVAS_SIZE) {
        f++;
    }

    lv_draw_label_dsc_t label_dsc;
    init_label_dsc(&label_dsc, LVGL_FOREGROUND, fonts[f], LV_TEXT_ALIGN_CENTER);
    lv_canvas_draw_text(canvas, 0, 3 + f, CANVAS_SIZE, &label_dsc, name);

    // Rotate canvas
    rotate_canvas(canvas, cbuf);
}

#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
// Used only from the display work queue, like all drawing.
static int64_t charging_since;
static bool was_charging;
static lv_timer_t *charging_timer; // redraws the time once a minute, paused on battery power

static void charging_timer_cb(lv_timer_t *timer) {
    struct zmk_widget_status *widget;
    SYS_SLIST_FOR_EACH_CONTAINER(&widgets, widget, node) {
        widget->state.charging_minutes = (k_uptime_get() - charging_since) / 60000;
        draw_top(widget->obj, widget->cbuf, &widget->state);
    }
}

static void track_charging(bool charging) {
    if (charging == was_charging) {
        return;
    }
    was_charging = charging;

    if (charging) {
        charging_since = k_uptime_get();
        lv_timer_reset(charging_timer);
        lv_timer_resume(charging_timer);
    } else {
        lv_timer_pause(charging_timer);
    }
}
#endif /* IS_ENABLED(CONFIG_USB_DEVICE_STACK) */

static void set_battery_status(struct zmk_widget_status *widget,
                               struct battery_status_state state) {
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    widget->state.charging = state.usb_present;
    if (state.usb_present) {
        widget->state.charging_minutes = (k_uptime_get() - charging_since) / 60000;
    }
#endif /* IS_ENABLED(CONFIG_USB_DEVICE_STACK) */

    widget->state.battery = state.level;

    draw_top(widget->obj, widget->cbuf, &widget->state);
}

static void battery_status_update_cb(struct battery_status_state state) {
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    track_charging(state.usb_present);
#endif /* IS_ENABLED(CONFIG_USB_DEVICE_STACK) */

    struct zmk_widget_status *widget;
    SYS_SLIST_FOR_EACH_CONTAINER(&widgets, widget, node) { set_battery_status(widget, state); }
}

static struct battery_status_state battery_status_get_state(const zmk_event_t *eh) {
    const struct zmk_battery_state_changed *ev = as_zmk_battery_state_changed(eh);

    return (struct battery_status_state){
        .level = (ev != NULL) ? ev->state_of_charge : zmk_battery_state_of_charge(),
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
        .usb_present = zmk_usb_is_powered(),
#endif /* IS_ENABLED(CONFIG_USB_DEVICE_STACK) */
    };
}

ZMK_DISPLAY_WIDGET_LISTENER(widget_battery_status, struct battery_status_state,
                            battery_status_update_cb, battery_status_get_state)

ZMK_SUBSCRIPTION(widget_battery_status, zmk_battery_state_changed);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(widget_battery_status, zmk_usb_conn_state_changed);
#endif /* IS_ENABLED(CONFIG_USB_DEVICE_STACK) */

static void set_output_status(struct zmk_widget_status *widget,
                              const struct output_status_state *state) {
    widget->state.selected_endpoint = state->selected_endpoint;
    widget->state.active_profile_index = state->active_profile_index;
    widget->state.active_profile_connected = state->active_profile_connected;
    widget->state.active_profile_bonded = state->active_profile_bonded;
    for (int i = 0; i < NICEVIEW_PROFILE_COUNT; ++i) {
        widget->state.profiles_connected[i] = state->profiles_connected[i];
        widget->state.profiles_bonded[i] = state->profiles_bonded[i];
    }

    draw_middle(widget->obj, widget->cbuf2, &widget->state);
}

static void output_status_update_cb(struct output_status_state state) {
    struct zmk_widget_status *widget;
    SYS_SLIST_FOR_EACH_CONTAINER(&widgets, widget, node) { set_output_status(widget, &state); }
}

static struct output_status_state output_status_get_state(const zmk_event_t *_eh) {
    struct output_status_state state = {
        .selected_endpoint = zmk_endpoints_selected(),
        .active_profile_index = zmk_ble_active_profile_index(),
        .active_profile_connected = zmk_ble_active_profile_is_connected(),
        .active_profile_bonded = !zmk_ble_active_profile_is_open(),
    };
    for (int i = 0; i < MIN(NICEVIEW_PROFILE_COUNT, ZMK_BLE_PROFILE_COUNT); ++i) {
        state.profiles_connected[i] = zmk_ble_profile_is_connected(i);
        state.profiles_bonded[i] = !zmk_ble_profile_is_open(i);
    }
    return state;
}

ZMK_DISPLAY_WIDGET_LISTENER(widget_output_status, struct output_status_state,
                            output_status_update_cb, output_status_get_state)
ZMK_SUBSCRIPTION(widget_output_status, zmk_endpoint_changed);

#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(widget_output_status, zmk_usb_conn_state_changed);
#endif
#if defined(CONFIG_ZMK_BLE)
ZMK_SUBSCRIPTION(widget_output_status, zmk_ble_active_profile_changed);
#endif

static void set_layer_status(struct zmk_widget_status *widget, struct layer_status_state state) {
    widget->state.layer_index = state.index;
    widget->state.layer_label = state.label;

    draw_bottom(widget->obj, widget->cbuf3, &widget->state);
}

static void layer_status_update_cb(struct layer_status_state state) {
    struct zmk_widget_status *widget;
    SYS_SLIST_FOR_EACH_CONTAINER(&widgets, widget, node) { set_layer_status(widget, state); }
}

static struct layer_status_state layer_status_get_state(const zmk_event_t *eh) {
    zmk_keymap_layer_index_t index = zmk_keymap_highest_layer_active();
    return (struct layer_status_state){
        .index = index, .label = zmk_keymap_layer_name(zmk_keymap_layer_index_to_id(index))};
}

ZMK_DISPLAY_WIDGET_LISTENER(widget_layer_status, struct layer_status_state, layer_status_update_cb,
                            layer_status_get_state)

ZMK_SUBSCRIPTION(widget_layer_status, zmk_layer_state_changed);

#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_FETCHING)

static void set_peripheral_battery_status(struct zmk_widget_status *widget,
                                          struct peripheral_battery_status_state state) {
    widget->state.peripheral_battery = state.level;

    draw_top(widget->obj, widget->cbuf, &widget->state);
}

static void peripheral_battery_status_update_cb(struct peripheral_battery_status_state state) {
    struct zmk_widget_status *widget;
    SYS_SLIST_FOR_EACH_CONTAINER(&widgets, widget, node) {
        set_peripheral_battery_status(widget, state);
    }
}

static struct peripheral_battery_status_state
peripheral_battery_status_get_state(const zmk_event_t *eh) {
    // Lily58/Corne-style splits have exactly one peripheral (the right half), source 0.
    // ZMK stores the level before raising the event, so reading it back is always current.
    uint8_t level = 0;
    if (zmk_split_central_get_peripheral_battery_level(0, &level) < 0) {
        level = 0;
    }

    return (struct peripheral_battery_status_state){.level = level};
}

ZMK_DISPLAY_WIDGET_LISTENER(widget_peripheral_battery_status,
                            struct peripheral_battery_status_state,
                            peripheral_battery_status_update_cb,
                            peripheral_battery_status_get_state)
ZMK_SUBSCRIPTION(widget_peripheral_battery_status, zmk_peripheral_battery_state_changed);

#endif /* IS_ENABLED(CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_FETCHING) */

int zmk_widget_status_init(struct zmk_widget_status *widget, lv_obj_t *parent) {
    widget->obj = lv_obj_create(parent);
    lv_obj_set_size(widget->obj, 160, 68);
    lv_obj_t *top = lv_canvas_create(widget->obj);
    lv_obj_align(top, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_canvas_set_buffer(top, widget->cbuf, CANVAS_SIZE, CANVAS_SIZE, LV_IMG_CF_TRUE_COLOR);
    lv_obj_t *middle = lv_canvas_create(widget->obj);
    lv_obj_align(middle, LV_ALIGN_TOP_LEFT, 24, 0);
    lv_canvas_set_buffer(middle, widget->cbuf2, CANVAS_SIZE, CANVAS_SIZE, LV_IMG_CF_TRUE_COLOR);
    lv_obj_t *bottom = lv_canvas_create(widget->obj);
    lv_obj_align(bottom, LV_ALIGN_TOP_LEFT, -44, 0);
    lv_canvas_set_buffer(bottom, widget->cbuf3, CANVAS_SIZE, CANVAS_SIZE, LV_IMG_CF_TRUE_COLOR);

    sys_slist_append(&widgets, &widget->node);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    if (charging_timer == NULL) {
        charging_timer = lv_timer_create(charging_timer_cb, 60000, NULL);
        lv_timer_pause(charging_timer);
    }
#endif /* IS_ENABLED(CONFIG_USB_DEVICE_STACK) */
    widget_battery_status_init();
    widget_output_status_init();
    widget_layer_status_init();
#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_FETCHING)
    widget_peripheral_battery_status_init();
#endif

    return 0;
}

lv_obj_t *zmk_widget_status_obj(struct zmk_widget_status *widget) { return widget->obj; }
