#include "clock_ui.h"
#include "weather.h"
#include "settings_store.h"

#include <math.h>

ClockFaceUi master_clock_ui;
ClockFaceUi screensaver_clock_ui;

namespace {

void hideScrollbarVisualsLocal(lv_obj_t *obj)
{
    if (!obj) {
        return;
    }

    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_width(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, LV_PART_SCROLLBAR);
    lv_obj_set_style_border_opa(obj, LV_OPA_TRANSP, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_opa(obj, LV_OPA_TRANSP, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_left(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_top(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_bottom(obj, 0, LV_PART_SCROLLBAR);
}

void disableDecorationInteractionLocal(lv_obj_t *obj)
{
    if (!obj) {
        return;
    }

    lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

const char *haSymbolForSlot(const HaSlotValue &slot)
{
    switch (slot.icon) {
    case HaIconKind::Bolt:
        return LV_SYMBOL_CHARGE;
    case HaIconKind::Home:
        return LV_SYMBOL_HOME;
    case HaIconKind::ArrowOut:
        return LV_SYMBOL_RIGHT;
    case HaIconKind::Power:
        return LV_SYMBOL_POWER;
    case HaIconKind::Battery:
        if (!slot.has_numeric) {
            return LV_SYMBOL_BATTERY_3;
        }
        if (slot.numeric_value >= 80.0f) {
            return LV_SYMBOL_BATTERY_FULL;
        }
        if (slot.numeric_value >= 55.0f) {
            return LV_SYMBOL_BATTERY_3;
        }
        if (slot.numeric_value >= 25.0f) {
            return LV_SYMBOL_BATTERY_2;
        }
        if (slot.numeric_value >= 10.0f) {
            return LV_SYMBOL_BATTERY_1;
        }
        return LV_SYMBOL_BATTERY_EMPTY;
    case HaIconKind::Sun:
    case HaIconKind::None:
    default:
        return "";
    }
}

void createMiniSunIcon(
    lv_obj_t *parent,
    lv_obj_t *&icon_out,
    lv_obj_t *&core_out,
    lv_obj_t *rays_out[8],
    lv_point_t ray_points[8][2])
{
    const lv_coord_t icon_size = scaleUi(18);
    icon_out = lv_obj_create(parent);
    lv_obj_remove_style_all(icon_out);
    lv_obj_set_size(icon_out, icon_size, icon_size);
    lv_obj_set_style_bg_opa(icon_out, LV_OPA_TRANSP, 0);
    hideScrollbarVisualsLocal(icon_out);
    disableDecorationInteractionLocal(icon_out);

    core_out = lv_obj_create(icon_out);
    lv_obj_remove_style_all(core_out);
    lv_obj_set_size(core_out, scaleUi(7), scaleUi(7));
    lv_obj_align(core_out, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(core_out, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(core_out, LV_OPA_COVER, 0);
    disableDecorationInteractionLocal(core_out);

    const float center = static_cast<float>(icon_size) * 0.5f;
    const float inner_r = static_cast<float>(scaleUi(5));
    const float outer_r = static_cast<float>(scaleUi(8));
    const lv_coord_t ray_width = max<lv_coord_t>(1, scaleUi(2));

    for (int i = 0; i < 8; ++i) {
        const float angle_rad = (-90.0f + static_cast<float>(i * 45)) * static_cast<float>(PI) / 180.0f;
        const float cos_val = cosf(angle_rad);
        const float sin_val = sinf(angle_rad);

        ray_points[i][0] = {
            static_cast<lv_coord_t>(lroundf(center + (cos_val * inner_r))),
            static_cast<lv_coord_t>(lroundf(center + (sin_val * inner_r)))};
        ray_points[i][1] = {
            static_cast<lv_coord_t>(lroundf(center + (cos_val * outer_r))),
            static_cast<lv_coord_t>(lroundf(center + (sin_val * outer_r)))};

        rays_out[i] = lv_line_create(icon_out);
        lv_line_set_points(rays_out[i], ray_points[i], 2);
        lv_obj_set_style_line_width(rays_out[i], ray_width, 0);
        lv_obj_set_style_line_rounded(rays_out[i], true, 0);
        lv_obj_set_style_line_opa(rays_out[i], LV_OPA_COVER, 0);
        hideScrollbarVisualsLocal(rays_out[i]);
        disableDecorationInteractionLocal(rays_out[i]);
    }
}

bool isLargeB1TileActive()
{
    return tileview && tileMaster && lv_tileview_get_tile_act(tileview) == tileMaster;
}

bool shouldShowStandbyClock()
{
    if (!isStandbyClockMode()) {
        return false;
    }

    lv_obj_t *active_tile = tileview ? lv_tileview_get_tile_act(tileview) : nullptr;
    return active_tile != tileMaster && active_tile != tileMasterClock;
}

void screen2OffTimerCallback(lv_timer_t *)
{
    screen2_timer = nullptr;
    if (screen2_bl_always_on || !isLargeB1TileActive()) {
        screen2_backlight_timed_out = false;
        return;
    }

    screen2_backlight_timed_out = true;
    safeSetBrightness(currentBrightnessTarget());
}

} // namespace

bool isBigSwitchOn()
{
    if (ui_big_button) {
        return lv_obj_has_state(ui_big_button, LV_STATE_CHECKED);
    }

    if (ui_master_clock_button) {
        return lv_obj_has_state(ui_master_clock_button, LV_STATE_CHECKED);
    }

    if (homekit_switches[8]) {
        return homekit_switches[8]->on->getVal();
    }

    return false;
}

void createClockFaceUi(
    ClockFaceUi &clock_ui,
    lv_obj_t *parent,
    lv_coord_t face_size,
    bool dimmed_hands,
    lv_event_cb_t face_event_cb)
{
    clock_ui = ClockFaceUi{};

    clock_ui.face = lv_obj_create(parent);
    lv_obj_set_size(clock_ui.face, face_size, face_size);
    lv_obj_center(clock_ui.face);
    lv_obj_set_style_radius(clock_ui.face, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(clock_ui.face, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(clock_ui.face, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(clock_ui.face, 0, 0);
    lv_obj_set_style_pad_all(clock_ui.face, 0, 0);
    lv_obj_set_style_anim_time(clock_ui.face, 0, LV_PART_SCROLLBAR);
    hideScrollbarVisualsLocal(clock_ui.face);

    if (face_event_cb) {
        lv_obj_add_flag(clock_ui.face, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(clock_ui.face, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(clock_ui.face, face_event_cb, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(clock_ui.face, face_event_cb, LV_EVENT_RELEASED, nullptr);
    } else {
        disableDecorationInteractionLocal(clock_ui.face);
    }

    // 1. Outer progress ring (Slot 3 SOC 0-100%, created first so it sits cleanly behind hands)
    const lv_coord_t ring_size = face_size - scaleUi(10);
    const lv_coord_t ring_width = max<lv_coord_t>(3, scaleUi(5));
    clock_ui.ring_arc = lv_arc_create(clock_ui.face);
    lv_obj_set_size(clock_ui.ring_arc, ring_size, ring_size);
    lv_obj_center(clock_ui.ring_arc);
    lv_arc_set_rotation(clock_ui.ring_arc, 270);
    lv_arc_set_bg_angles(clock_ui.ring_arc, 0, 360);
    lv_arc_set_range(clock_ui.ring_arc, 0, 100);
    lv_arc_set_value(clock_ui.ring_arc, 0);
    lv_obj_remove_style(clock_ui.ring_arc, nullptr, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(clock_ui.ring_arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(clock_ui.ring_arc, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(clock_ui.ring_arc, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(clock_ui.ring_arc, ring_width, LV_PART_MAIN);
    lv_obj_set_style_arc_width(clock_ui.ring_arc, ring_width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(clock_ui.ring_arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(clock_ui.ring_arc, LV_OPA_20, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(clock_ui.ring_arc, LV_OPA_80, LV_PART_INDICATOR);
    lv_obj_add_flag(clock_ui.ring_arc, LV_OBJ_FLAG_HIDDEN);
    hideScrollbarVisualsLocal(clock_ui.ring_arc);
    disableDecorationInteractionLocal(clock_ui.ring_arc);

    // 2. Weather complication
    clock_ui.weather_group = lv_obj_create(clock_ui.face);
    lv_obj_remove_style_all(clock_ui.weather_group);
    lv_obj_set_size(clock_ui.weather_group, scaleUi(156), scaleUi(58));
    lv_obj_set_style_bg_opa(clock_ui.weather_group, LV_OPA_TRANSP, 0);
    lv_obj_set_style_layout(clock_ui.weather_group, LV_LAYOUT_FLEX, 0);
    lv_obj_set_flex_flow(clock_ui.weather_group, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(clock_ui.weather_group, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(clock_ui.weather_group, 0, 0);
    lv_obj_set_style_pad_gap(clock_ui.weather_group, scaleUi(10), 0);
    lv_obj_add_flag(clock_ui.weather_group, LV_OBJ_FLAG_HIDDEN);
    hideScrollbarVisualsLocal(clock_ui.weather_group);
    disableDecorationInteractionLocal(clock_ui.weather_group);

    clock_ui.weather_icon = lv_obj_create(clock_ui.weather_group);
    lv_obj_remove_style_all(clock_ui.weather_icon);
    lv_obj_set_size(clock_ui.weather_icon, scaleUi(42), scaleUi(42));
    lv_obj_set_style_bg_opa(clock_ui.weather_icon, LV_OPA_TRANSP, 0);
    disableDecorationInteractionLocal(clock_ui.weather_icon);

    clock_ui.weather_sun_core = lv_obj_create(clock_ui.weather_icon);
    lv_obj_remove_style_all(clock_ui.weather_sun_core);
    lv_obj_set_size(clock_ui.weather_sun_core, scaleUi(18), scaleUi(18));
    lv_obj_align(clock_ui.weather_sun_core, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(clock_ui.weather_sun_core, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(clock_ui.weather_sun_core, LV_OPA_COVER, 0);
    disableDecorationInteractionLocal(clock_ui.weather_sun_core);

    const lv_coord_t sun_center = scaleUi(21);
    const float sun_inner_radius = static_cast<float>(scaleUi(12));
    const float sun_outer_radius = static_cast<float>(scaleUi(18));
    for (int i = 0; i < 8; ++i) {
        const float angle_deg = -90.0f + static_cast<float>(i * 45);
        const float angle_rad = angle_deg * static_cast<float>(PI) / 180.0f;
        const float cos_value = cosf(angle_rad);
        const float sin_value = sinf(angle_rad);

        clock_ui.weather_sun_ray_points[i][0] = {
            static_cast<lv_coord_t>(lroundf(static_cast<float>(sun_center) + (cos_value * sun_inner_radius))),
            static_cast<lv_coord_t>(lroundf(static_cast<float>(sun_center) + (sin_value * sun_inner_radius)))};
        clock_ui.weather_sun_ray_points[i][1] = {
            static_cast<lv_coord_t>(lroundf(static_cast<float>(sun_center) + (cos_value * sun_outer_radius))),
            static_cast<lv_coord_t>(lroundf(static_cast<float>(sun_center) + (sin_value * sun_outer_radius)))};
        clock_ui.weather_sun_rays[i] = lv_line_create(clock_ui.weather_icon);
        lv_line_set_points(clock_ui.weather_sun_rays[i], clock_ui.weather_sun_ray_points[i], 2);
        lv_obj_set_style_line_width(clock_ui.weather_sun_rays[i], scaleUi(2), 0);
        lv_obj_set_style_line_rounded(clock_ui.weather_sun_rays[i], true, 0);
        lv_obj_set_style_line_opa(clock_ui.weather_sun_rays[i], LV_OPA_COVER, 0);
        hideScrollbarVisualsLocal(clock_ui.weather_sun_rays[i]);
        disableDecorationInteractionLocal(clock_ui.weather_sun_rays[i]);
    }

    const lv_coord_t cloud_rects[4][4] = {
        {scaleUi(3), scaleUi(14), scaleUi(15), scaleUi(15)},
        {scaleUi(13), scaleUi(8), scaleUi(18), scaleUi(18)},
        {scaleUi(26), scaleUi(14), scaleUi(13), scaleUi(13)},
        {scaleUi(8), scaleUi(21), scaleUi(28), scaleUi(11)},
    };
    for (int i = 0; i < 4; ++i) {
        clock_ui.weather_cloud_parts[i] = lv_obj_create(clock_ui.weather_icon);
        lv_obj_remove_style_all(clock_ui.weather_cloud_parts[i]);
        lv_obj_set_size(clock_ui.weather_cloud_parts[i], cloud_rects[i][2], cloud_rects[i][3]);
        lv_obj_set_pos(clock_ui.weather_cloud_parts[i], cloud_rects[i][0], cloud_rects[i][1]);
        lv_obj_set_style_radius(clock_ui.weather_cloud_parts[i], (i == 3) ? scaleUi(6) : LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(clock_ui.weather_cloud_parts[i], LV_OPA_COVER, 0);
        disableDecorationInteractionLocal(clock_ui.weather_cloud_parts[i]);
    }

    const lv_coord_t rain_rects[3][4] = {
        {scaleUi(11), scaleUi(31), scaleUi(2), scaleUi(8)},
        {scaleUi(20), scaleUi(33), scaleUi(2), scaleUi(8)},
        {scaleUi(29), scaleUi(31), scaleUi(2), scaleUi(8)},
    };
    for (int i = 0; i < 3; ++i) {
        clock_ui.weather_rain_lines[i] = lv_obj_create(clock_ui.weather_icon);
        lv_obj_remove_style_all(clock_ui.weather_rain_lines[i]);
        lv_obj_set_size(clock_ui.weather_rain_lines[i], rain_rects[i][2], rain_rects[i][3]);
        lv_obj_set_pos(clock_ui.weather_rain_lines[i], rain_rects[i][0], rain_rects[i][1]);
        lv_obj_set_style_radius(clock_ui.weather_rain_lines[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(clock_ui.weather_rain_lines[i], LV_OPA_COVER, 0);
        disableDecorationInteractionLocal(clock_ui.weather_rain_lines[i]);
    }

    clock_ui.weather_temp_label = lv_label_create(clock_ui.weather_group);
    lv_label_set_text(clock_ui.weather_temp_label, "--°");
    lv_obj_set_style_text_font(clock_ui.weather_temp_label, &lv_font_montserrat_28, 0);
    disableDecorationInteractionLocal(clock_ui.weather_temp_label);

    // 3. Home Assistant complication (compact 2-row flex container)
    clock_ui.ha_group = lv_obj_create(clock_ui.face);
    lv_obj_remove_style_all(clock_ui.ha_group);
    lv_obj_set_size(clock_ui.ha_group, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(clock_ui.ha_group, LV_OPA_TRANSP, 0);
    lv_obj_set_style_layout(clock_ui.ha_group, LV_LAYOUT_FLEX, 0);
    lv_obj_set_flex_flow(clock_ui.ha_group, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(clock_ui.ha_group, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(clock_ui.ha_group, 0, 0);
    lv_obj_set_style_pad_row(clock_ui.ha_group, scaleUi(5), 0);
    lv_obj_add_flag(clock_ui.ha_group, LV_OBJ_FLAG_HIDDEN);
    hideScrollbarVisualsLocal(clock_ui.ha_group);
    disableDecorationInteractionLocal(clock_ui.ha_group);

    clock_ui.ha_top_row = lv_obj_create(clock_ui.ha_group);
    lv_obj_remove_style_all(clock_ui.ha_top_row);
    lv_obj_set_size(clock_ui.ha_top_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(clock_ui.ha_top_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_layout(clock_ui.ha_top_row, LV_LAYOUT_FLEX, 0);
    lv_obj_set_flex_flow(clock_ui.ha_top_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(clock_ui.ha_top_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(clock_ui.ha_top_row, 0, 0);
    lv_obj_set_style_pad_column(clock_ui.ha_top_row, scaleUi(16), 0);
    hideScrollbarVisualsLocal(clock_ui.ha_top_row);
    disableDecorationInteractionLocal(clock_ui.ha_top_row);

    for (int i = 0; i < kHaSlotCount; ++i) {
        lv_obj_t *slot_parent = (i < 2) ? clock_ui.ha_top_row : clock_ui.ha_group;
        lv_obj_t *item = lv_obj_create(slot_parent);
        lv_obj_remove_style_all(item);
        lv_obj_set_size(item, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(item, LV_OPA_TRANSP, 0);
        lv_obj_set_style_layout(item, LV_LAYOUT_FLEX, 0);
        lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(item, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_all(item, 0, 0);
        lv_obj_set_style_pad_column(item, scaleUi(5), 0);
        lv_obj_add_flag(item, LV_OBJ_FLAG_HIDDEN);
        hideScrollbarVisualsLocal(item);
        disableDecorationInteractionLocal(item);
        clock_ui.ha_slot_items[i] = item;

        createMiniSunIcon(
            item,
            clock_ui.ha_slot_sun_icons[i],
            clock_ui.ha_slot_sun_cores[i],
            clock_ui.ha_slot_sun_rays[i],
            clock_ui.ha_slot_sun_ray_points[i]);
        lv_obj_add_flag(clock_ui.ha_slot_sun_icons[i], LV_OBJ_FLAG_HIDDEN);

        lv_obj_t *sym = lv_label_create(item);
        lv_label_set_text(sym, "");
        lv_obj_set_style_text_font(sym, (i < 2) ? &lv_font_montserrat_18 : &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_opa(sym, LV_OPA_90, 0);
        lv_obj_add_flag(sym, LV_OBJ_FLAG_HIDDEN);
        disableDecorationInteractionLocal(sym);
        clock_ui.ha_slot_symbol_labels[i] = sym;

        lv_obj_t *val = lv_label_create(item);
        lv_label_set_text(val, "--");
        lv_obj_set_style_text_font(val, (i < 2) ? &lv_font_montserrat_24 : &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_opa(val, (i < 2) ? LV_OPA_COVER : LV_OPA_90, 0);
        disableDecorationInteractionLocal(val);
        clock_ui.ha_slot_value_labels[i] = val;
    }

    // 4. Clock hands & center dot (created last so hands always sweep cleanly over complications)
    clock_ui.hour_hand = lv_line_create(clock_ui.face);
    lv_obj_set_size(clock_ui.hour_hand, face_size, face_size);
    lv_obj_set_pos(clock_ui.hour_hand, 0, 0);
    lv_obj_set_style_line_width(clock_ui.hour_hand, scaleUi(6), 0);
    lv_obj_set_style_line_rounded(clock_ui.hour_hand, true, 0);
    lv_obj_set_style_line_opa(clock_ui.hour_hand, dimmed_hands ? LV_OPA_90 : LV_OPA_COVER, 0);
    disableDecorationInteractionLocal(clock_ui.hour_hand);

    clock_ui.minute_hand = lv_line_create(clock_ui.face);
    lv_obj_set_size(clock_ui.minute_hand, face_size, face_size);
    lv_obj_set_pos(clock_ui.minute_hand, 0, 0);
    lv_obj_set_style_line_width(clock_ui.minute_hand, scaleUi(4), 0);
    lv_obj_set_style_line_rounded(clock_ui.minute_hand, true, 0);
    lv_obj_set_style_line_opa(clock_ui.minute_hand, dimmed_hands ? LV_OPA_80 : LV_OPA_COVER, 0);
    disableDecorationInteractionLocal(clock_ui.minute_hand);

    clock_ui.second_hand = lv_line_create(clock_ui.face);
    lv_obj_set_size(clock_ui.second_hand, face_size, face_size);
    lv_obj_set_pos(clock_ui.second_hand, 0, 0);
    lv_obj_set_style_line_width(clock_ui.second_hand, scaleUi(2), 0);
    lv_obj_set_style_line_rounded(clock_ui.second_hand, true, 0);
    lv_obj_set_style_line_opa(clock_ui.second_hand, dimmed_hands ? LV_OPA_70 : LV_OPA_COVER, 0);
    disableDecorationInteractionLocal(clock_ui.second_hand);

    clock_ui.center_dot = lv_obj_create(clock_ui.face);
    lv_obj_remove_style_all(clock_ui.center_dot);
    lv_obj_set_size(clock_ui.center_dot, scaleUi(10), scaleUi(10));
    lv_obj_center(clock_ui.center_dot);
    lv_obj_set_style_radius(clock_ui.center_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(clock_ui.center_dot, LV_OPA_90, 0);
    disableDecorationInteractionLocal(clock_ui.center_dot);
}

void applyClockFaceAccentColor(ClockFaceUi &clock_ui, lv_color_t color)
{
    if (clock_ui.hour_hand) {
        lv_obj_set_style_line_color(clock_ui.hour_hand, color, 0);
    }
    if (clock_ui.minute_hand) {
        lv_obj_set_style_line_color(clock_ui.minute_hand, color, 0);
    }
    if (clock_ui.second_hand) {
        lv_obj_set_style_line_color(clock_ui.second_hand, color, 0);
    }
    if (clock_ui.center_dot) {
        lv_obj_set_style_bg_color(clock_ui.center_dot, color, 0);
    }
    if (clock_ui.ring_arc) {
        lv_obj_set_style_arc_color(clock_ui.ring_arc, color, LV_PART_MAIN);
        lv_obj_set_style_arc_color(clock_ui.ring_arc, color, LV_PART_INDICATOR);
    }
    if (clock_ui.weather_temp_label) {
        lv_obj_set_style_text_color(clock_ui.weather_temp_label, color, 0);
    }
    if (clock_ui.weather_sun_core) {
        lv_obj_set_style_bg_color(clock_ui.weather_sun_core, color, 0);
    }
    for (lv_obj_t *ray : clock_ui.weather_sun_rays) {
        if (ray) {
            lv_obj_set_style_line_color(ray, color, 0);
        }
    }
    for (lv_obj_t *cloud_part : clock_ui.weather_cloud_parts) {
        if (cloud_part) {
            lv_obj_set_style_bg_color(cloud_part, color, 0);
        }
    }
    for (lv_obj_t *rain_line : clock_ui.weather_rain_lines) {
        if (rain_line) {
            lv_obj_set_style_bg_color(rain_line, color, 0);
        }
    }

    for (int i = 0; i < kHaSlotCount; ++i) {
        if (clock_ui.ha_slot_sun_cores[i]) {
            lv_obj_set_style_bg_color(clock_ui.ha_slot_sun_cores[i], color, 0);
        }
        for (lv_obj_t *ray : clock_ui.ha_slot_sun_rays[i]) {
            if (ray) {
                lv_obj_set_style_line_color(ray, color, 0);
            }
        }
        if (clock_ui.ha_slot_symbol_labels[i]) {
            lv_obj_set_style_text_color(clock_ui.ha_slot_symbol_labels[i], color, 0);
        }
        if (clock_ui.ha_slot_value_labels[i]) {
            lv_obj_set_style_text_color(clock_ui.ha_slot_value_labels[i], color, 0);
        }
    }
}

void setClockFaceWeatherGlyph(ClockFaceUi &clock_ui, WeatherGlyph glyph)
{
    const bool show_sun = (glyph == WeatherGlyph::Sun);
    const bool show_cloud = (glyph == WeatherGlyph::Cloud || glyph == WeatherGlyph::Rain);
    const bool show_rain = (glyph == WeatherGlyph::Rain);

    if (clock_ui.weather_sun_core) {
        if (show_sun) {
            lv_obj_clear_flag(clock_ui.weather_sun_core, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(clock_ui.weather_sun_core, LV_OBJ_FLAG_HIDDEN);
        }
    }

    for (lv_obj_t *ray : clock_ui.weather_sun_rays) {
        if (!ray) continue;
        if (show_sun) {
            lv_obj_clear_flag(ray, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(ray, LV_OBJ_FLAG_HIDDEN);
        }
    }

    for (lv_obj_t *cloud_part : clock_ui.weather_cloud_parts) {
        if (!cloud_part) continue;
        if (show_cloud) {
            lv_obj_clear_flag(cloud_part, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(cloud_part, LV_OBJ_FLAG_HIDDEN);
        }
    }

    for (lv_obj_t *rain_line : clock_ui.weather_rain_lines) {
        if (!rain_line) continue;
        if (show_rain) {
            lv_obj_clear_flag(rain_line, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(rain_line, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void applyClockAccentColor(lv_color_t color)
{
    applyClockFaceAccentColor(screensaver_clock_ui, color);
}

void updateMasterClockAppearance()
{
    if (!ui_master_clock_button) {
        return;
    }

    const bool inverted = isBigSwitchOn();
    const lv_color_t accent = inverted ? lv_color_black() : active_switch_color;
    const lv_color_t background = inverted ? active_switch_color : lv_color_black();

    lv_obj_set_style_bg_color(ui_master_clock_button, background, 0);
    lv_obj_set_style_bg_color(ui_master_clock_button, background, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(ui_master_clock_button, background, LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(ui_master_clock_button, background, LV_STATE_CHECKED | LV_STATE_PRESSED);

    applyClockFaceAccentColor(master_clock_ui, accent);
}

void syncScreen2IdleTimer()
{
    if (!screen2_bl_always_on && isLargeB1TileActive()) {
        screen2_backlight_timed_out = false;
        if (screen2_timer) {
            lv_timer_reset(screen2_timer);
        } else {
            screen2_timer = lv_timer_create(screen2OffTimerCallback, kScreen2BacklightIdleMs, nullptr);
            if (screen2_timer) {
                lv_timer_set_repeat_count(screen2_timer, 1);
            }
        }
        return;
    }

    if (screen2_timer) {
        lv_timer_del(screen2_timer);
        screen2_timer = nullptr;
    }
    screen2_backlight_timed_out = false;
}

void applyPixelShiftOffset(int shift_x, int shift_y)
{
    const int safe_crop = pixelShiftSafeCropInset();
    pixel_shift_x = constrain(shift_x, -safe_crop, safe_crop);
    pixel_shift_y = constrain(shift_y, -safe_crop, safe_crop);

    if (ui_root) {
        lv_obj_set_pos(ui_root, uiMetrics().canvas_x, uiMetrics().canvas_y);
    }

    if (ui_shift_layer) {
        lv_obj_set_pos(ui_shift_layer, -safe_crop + pixel_shift_x, -safe_crop + pixel_shift_y);
    }

    if (screensaver_clock_layer) {
        lv_obj_set_pos(screensaver_clock_layer, 0, 0);
    }

    if (screensaver_clock_ui.face && screensaver_clock_layer) {
        const lv_coord_t face_w = lv_obj_get_width(screensaver_clock_ui.face);
        const lv_coord_t face_h = lv_obj_get_height(screensaver_clock_ui.face);
        const lv_coord_t layer_w = lv_obj_get_width(screensaver_clock_layer);
        const lv_coord_t layer_h = lv_obj_get_height(screensaver_clock_layer);
        const lv_coord_t base_x = (layer_w - face_w) / 2;
        const lv_coord_t base_y = (layer_h - face_h) / 2;
        lv_obj_set_pos(screensaver_clock_ui.face, base_x, base_y);
    }
}

void updateMasterClockMode()
{
    if (!ui_master_clock_button || !ui_master_clock_info) {
        return;
    }

    if (isClockButtonEnabled()) {
        lv_obj_add_flag(ui_master_clock_info, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(ui_master_clock_button, LV_OBJ_FLAG_HIDDEN);
        updateMasterClockAppearance();
        if (isMasterClockTileActive()) {
            updateMasterClock(true);
        }
    } else {
        lv_obj_add_flag(ui_master_clock_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(ui_master_clock_info, LV_OBJ_FLAG_HIDDEN);
    }
}

void applyPixelShiftSetting(bool enabled, bool persist)
{
    oled_pixel_shift_enabled = supportsPixelShift() && enabled;
    if (!oled_pixel_shift_enabled) {
        applyPixelShiftOffset(0, 0);
    }

    if (persist) {
        saveSettingsToNVS();
    }
}

void applyClockButtonSetting(bool enabled, bool persist)
{
    clock_button_screen_enabled = supportsClockSaver() && enabled;
    updateMasterClockMode();

    if (persist) {
        saveSettingsToNVS();
    }
}

void applyStandbyModeSetting(StandbyMode mode, bool persist)
{
    if (mode == StandbyMode::ClockSaver && !supportsClockSaver()) {
        mode = StandbyMode::Dim;
    }

    standby_mode = mode;
    if (standby_mode == StandbyMode::Disabled) {
        exitStandby(false);
    } else if (standby_active) {
        refreshStandbyPresentation();
    }

    if (persist) {
        saveSettingsToNVS();
    }
}

void applyStandbyIdleSetting(uint32_t idle_ms, bool persist)
{
    standby_idle_ms = constrain(idle_ms, kStandbyMinIdleMs, kStandbyMaxIdleMs);
    if (persist) {
        saveSettingsToNVS();
    }
}

void applyStandbyBrightnessSetting(int brightness, bool persist)
{
    standby_brightness = constrain(brightness, 1, boardProfile().brightness_levels);
    if (standby_active) {
        safeSetBrightness(currentBrightnessTarget());
    }

    if (persist) {
        saveSettingsToNVS();
    }
}

void applyTimezoneSettingIndex(int index, bool persist)
{
    timezone_index = constrain(index, 0, kNumTimezones - 1);

    applyTimezoneSetting(true);
    refreshAllClockFaces(true);

    if (persist) {
        saveSettingsToNVS();
    }
}

void setClockHandPoints(lv_point_t points[2], float angle_deg, lv_coord_t cx, lv_coord_t cy, lv_coord_t length, lv_coord_t tail)
{
    const float angle_rad = angle_deg * static_cast<float>(PI) / 180.0f;
    const float cos_value = cosf(angle_rad);
    const float sin_value = sinf(angle_rad);

    points[0].x = static_cast<lv_coord_t>(cx - static_cast<lv_coord_t>(cos_value * tail));
    points[0].y = static_cast<lv_coord_t>(cy - static_cast<lv_coord_t>(sin_value * tail));
    points[1].x = static_cast<lv_coord_t>(cx + static_cast<lv_coord_t>(cos_value * length));
    points[1].y = static_cast<lv_coord_t>(cy + static_cast<lv_coord_t>(sin_value * length));
}

void updateClockFace(ClockFaceUi &clock_ui, bool force, bool allow_ha)
{
    if (!clock_ui.face || !clock_ui.hour_hand || !clock_ui.minute_hand || !clock_ui.second_hand) {
        return;
    }

    int hour = 0;
    int minute = 0;
    int second = 0;
    getScreensaverClockTime(hour, minute, second);

    if (!force && second == clock_ui.last_second) {
        return;
    }
    clock_ui.last_second = second;

    const lv_coord_t face_size = lv_obj_get_width(clock_ui.face);
    const lv_coord_t cx = face_size / 2;
    const lv_coord_t cy = face_size / 2;
    const lv_coord_t hour_length = (face_size * 26) / 100;
    const lv_coord_t minute_length = (face_size * 38) / 100;
    const lv_coord_t second_length = (face_size * 42) / 100;
    const lv_coord_t hour_tail = (face_size * 4) / 100;
    const lv_coord_t minute_tail = (face_size * 5) / 100;
    const lv_coord_t second_tail = (face_size * 7) / 100;

    const float hour_angle = ((hour % 12) + (minute / 60.0f)) * 30.0f - 90.0f;
    const float minute_angle = (minute + (second / 60.0f)) * 6.0f - 90.0f;
    const float second_angle = second * 6.0f - 90.0f;

    setClockHandPoints(clock_ui.hour_points, hour_angle, cx, cy, hour_length, hour_tail);
    setClockHandPoints(clock_ui.minute_points, minute_angle, cx, cy, minute_length, minute_tail);
    setClockHandPoints(clock_ui.second_points, second_angle, cx, cy, second_length, second_tail);

    lv_line_set_points(clock_ui.hour_hand, clock_ui.hour_points, 2);
    lv_line_set_points(clock_ui.minute_hand, clock_ui.minute_points, 2);
    lv_line_set_points(clock_ui.second_hand, clock_ui.second_points, 2);

    // Home Assistant outer ring + compact values
    const HaSnapshot ha = getHomeAssistantSnapshot();
    const bool ha_active = allow_ha && ha.enabled && ha.configured && ha.has_any_valid;

    if (clock_ui.ring_arc) {
        const HaSlotValue &ring_slot = ha.slots[2];
        const bool show_ring = ha_active && ha.slot3_as_ring && ring_slot.configured && ring_slot.valid && ring_slot.has_numeric;
        if (show_ring) {
            const int pct = constrain(static_cast<int>(lroundf(ring_slot.numeric_value)), 0, 100);
            lv_arc_set_value(clock_ui.ring_arc, pct);
            lv_obj_clear_flag(clock_ui.ring_arc, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(clock_ui.ring_arc, LV_OBJ_FLAG_HIDDEN);
        }
    }

    bool top_row_visible = false;
    bool ha_text_visible = false;
    size_t top_row_chars = 0;

    for (int i = 0; i < kHaSlotCount; ++i) {
        const HaSlotValue &slot = ha.slots[i];
        const bool show_slot = ha_active && slot.configured && slot.valid && slot.display_text.length() > 0;
        if (!clock_ui.ha_slot_items[i]) {
            continue;
        }

        if (!show_slot) {
            lv_obj_add_flag(clock_ui.ha_slot_items[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }

        ha_text_visible = true;
        if (i < 2) {
            top_row_visible = true;
            top_row_chars += slot.display_text.length();
        }

        lv_obj_clear_flag(clock_ui.ha_slot_items[i], LV_OBJ_FLAG_HIDDEN);

        const bool show_sun = (slot.icon == HaIconKind::Sun);
        const char *sym = haSymbolForSlot(slot);
        const bool show_sym = (!show_sun && sym && sym[0] != '\0');

        if (clock_ui.ha_slot_sun_icons[i]) {
            if (show_sun) {
                lv_obj_clear_flag(clock_ui.ha_slot_sun_icons[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(clock_ui.ha_slot_sun_icons[i], LV_OBJ_FLAG_HIDDEN);
            }
        }

        if (clock_ui.ha_slot_symbol_labels[i]) {
            if (show_sym) {
                lv_label_set_text(clock_ui.ha_slot_symbol_labels[i], sym);
                lv_obj_clear_flag(clock_ui.ha_slot_symbol_labels[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(clock_ui.ha_slot_symbol_labels[i], LV_OBJ_FLAG_HIDDEN);
            }
        }

        if (clock_ui.ha_slot_value_labels[i]) {
            lv_label_set_text(clock_ui.ha_slot_value_labels[i], slot.display_text.c_str());
        }
    }

    if (clock_ui.ha_top_row) {
        if (top_row_visible) {
            lv_obj_clear_flag(clock_ui.ha_top_row, LV_OBJ_FLAG_HIDDEN);
            const lv_font_t *row1_font = (top_row_chars > 11) ? &lv_font_montserrat_18 : &lv_font_montserrat_24;
            for (int i = 0; i < 2; ++i) {
                if (clock_ui.ha_slot_value_labels[i]) {
                    lv_obj_set_style_text_font(clock_ui.ha_slot_value_labels[i], row1_font, 0);
                }
            }
        } else {
            lv_obj_add_flag(clock_ui.ha_top_row, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // Weather complication
    const bool show_weather = shouldShowClockWeather() && clock_ui.weather_group && clock_ui.weather_temp_label;
    if (show_weather) {
        weather_glyph = glyphForWeatherCode(weather_code, weather_is_day);
        setClockFaceWeatherGlyph(clock_ui, weather_glyph);
        lv_label_set_text_fmt(clock_ui.weather_temp_label, "%d°", weather_temperature_c);
        lv_obj_clear_flag(clock_ui.weather_group, LV_OBJ_FLAG_HIDDEN);
    } else if (clock_ui.weather_group) {
        lv_obj_add_flag(clock_ui.weather_group, LV_OBJ_FLAG_HIDDEN);
    }

    if (clock_ui.ha_group) {
        if (ha_text_visible) {
            lv_obj_clear_flag(clock_ui.ha_group, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(clock_ui.ha_group, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // Simultaneous placement when both Weather and Home Assistant are visible;
    // otherwise single complication avoids the hour hand dynamically.
    const float hour_angle_rad = hour_angle * static_cast<float>(PI) / 180.0f;
    const bool hour_hand_in_top_half = sinf(hour_angle_rad) < 0.0f;
    const lv_coord_t single_offset = face_size / 4;

    if (show_weather && ha_text_visible) {
        lv_obj_align(clock_ui.weather_group, LV_ALIGN_CENTER, 0, -(face_size * 22) / 100);
        lv_obj_align(clock_ui.ha_group, LV_ALIGN_CENTER, 0, (face_size * 24) / 100);
    } else if (show_weather) {
        lv_obj_align(
            clock_ui.weather_group,
            LV_ALIGN_CENTER,
            0,
            hour_hand_in_top_half ? single_offset : -single_offset);
    } else if (ha_text_visible && clock_ui.ha_group) {
        lv_obj_align(
            clock_ui.ha_group,
            LV_ALIGN_CENTER,
            0,
            hour_hand_in_top_half ? single_offset : -single_offset);
    }
}

void updateMasterClock(bool force)
{
    if (!ui_master_clock_button || lv_obj_has_flag(ui_master_clock_button, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }

    if (!isMasterClockTileActive()) {
        return;
    }

    const HaSnapshot ha = getHomeAssistantSnapshot();
    updateClockFace(master_clock_ui, force, shouldShowHomeAssistantOnClockButton(ha));
}

void updateScreensaverClock(bool force)
{
    const HaSnapshot ha = getHomeAssistantSnapshot();
    updateClockFace(screensaver_clock_ui, force, shouldShowHomeAssistantOnClockSaver(ha));
}

void refreshAllClockFaces(bool force)
{
    if (screensaver_clock_ui.face && (force || (standby_active && shouldShowStandbyClock()))) {
        updateScreensaverClock(force);
    }
    if (isMasterClockTileActive()) {
        updateMasterClock(force);
    }
}

void refreshStandbyPresentation()
{
    if (!screensaver_overlay || !standby_active) {
        return;
    }

    const bool show_clock = shouldShowStandbyClock();
    const bool transparent_overlay = standby_mode == StandbyMode::Dim
                                     || (standby_mode == StandbyMode::ClockSaver && !show_clock);
    lv_obj_set_style_bg_opa(
        screensaver_overlay,
        transparent_overlay ? LV_OPA_TRANSP : LV_OPA_COVER,
        0);

    if (screensaver_clock_layer) {
        if (show_clock) {
            lv_obj_clear_flag(screensaver_clock_layer, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(screensaver_clock_layer, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (show_clock) {
        updateScreensaverClock(true);
    }
    safeSetBrightness(currentBrightnessTarget());
}

void enterStandby()
{
    if (!screensaver_overlay || standby_active || !isStandbyEnabled()) {
        return;
    }

    standby_active = true;
    lv_obj_move_foreground(screensaver_overlay);
    lv_obj_clear_flag(screensaver_overlay, LV_OBJ_FLAG_HIDDEN);
    updateScrollbarModes();
    refreshStandbyPresentation();
}

void exitStandby(bool user_wake)
{
    if (!screensaver_overlay || !standby_active) {
        return;
    }

    standby_active = false;
    lv_obj_add_flag(screensaver_overlay, LV_OBJ_FLAG_HIDDEN);
    updateScrollbarModes();

    if (user_wake) {
        lv_disp_trig_activity(nullptr);
        syncScreen2IdleTimer();
    }
    safeSetBrightness(currentBrightnessTarget());
}

void updateOledProtection()
{
    static unsigned long last_shift_update = 0;
    static unsigned long last_clock_update = 0;
    static size_t shift_index = 0;
    if (!supportsPixelShift() && !isStandbyEnabled()) {
        if (standby_active) {
            exitStandby(false);
        }
        applyPixelShiftOffset(0, 0);
        return;
    }

    const unsigned long now = millis();
    const uint32_t inactive_time = lv_disp_get_inactive_time(nullptr);

    if (isStandbyEnabled()) {
        if (!standby_active && inactive_time >= standby_idle_ms) {
            enterStandby();
            last_clock_update = now;
        }
    } else if (standby_active) {
        exitStandby(false);
    }

    if (standby_active && shouldShowStandbyClock()
        && (last_clock_update == 0 || now - last_clock_update >= 1000UL)) {
        updateScreensaverClock(false);
        last_clock_update = now;
    }

    if (isPixelShiftEnabled()) {
        if (last_shift_update == 0) {
            shift_index = 0;
            applyPixelShiftOffset(0, 0);
            last_shift_update = now;
        } else if (now - last_shift_update >= kPixelShiftIntervalMs) {
            shift_index = (shift_index + 1U) % kPixelShiftStepCount;
            applyPixelShiftOffset(
                static_cast<int>(kPixelShiftSteps[shift_index][0]) * kPixelShiftAmplitude,
                static_cast<int>(kPixelShiftSteps[shift_index][1]) * kPixelShiftAmplitude);
            last_shift_update = now;
        }
    } else {
        shift_index = 0;
        last_shift_update = 0;
        applyPixelShiftOffset(0, 0);
    }
}

void screensaver_overlay_event_handler(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_CLICKED && code != LV_EVENT_RELEASED) {
        return;
    }

    const bool switch_b1 = standby_active && isMasterClockTileActive();
    lv_event_stop_bubbling(e);
    lv_event_stop_processing(e);
    exitStandby(true);

    if (switch_b1) {
        const bool new_state = !isBigSwitchOn();
        updateLVGLState(8, new_state);
        if (homekit_switches[8]) {
            homekit_switches[8]->on->setVal(new_state);
        }
    }
}
