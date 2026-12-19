#pragma once

#include "app_state.h"
#include "home_assistant.h"

struct ClockFaceUi {
    lv_obj_t *face = nullptr;

    // Outer SOC / percentage progress ring (optional, Slot 3)
    lv_obj_t *ring_arc = nullptr;

    // Weather complication
    lv_obj_t *weather_group = nullptr;
    lv_obj_t *weather_icon = nullptr;
    lv_obj_t *weather_temp_label = nullptr;
    lv_obj_t *weather_sun_core = nullptr;
    lv_obj_t *weather_sun_rays[8] = {};
    lv_obj_t *weather_cloud_parts[4] = {};
    lv_obj_t *weather_rain_lines[3] = {};
    lv_point_t weather_sun_ray_points[8][2] = {};

    // Home Assistant complication (Row 1: Slot 1 & 2, Row 2: Slot 3)
    lv_obj_t *ha_group = nullptr;
    lv_obj_t *ha_top_row = nullptr;
    lv_obj_t *ha_slot_items[kHaSlotCount] = {};
    lv_obj_t *ha_slot_sun_icons[kHaSlotCount] = {};
    lv_obj_t *ha_slot_sun_cores[kHaSlotCount] = {};
    lv_obj_t *ha_slot_sun_rays[kHaSlotCount][8] = {};
    lv_point_t ha_slot_sun_ray_points[kHaSlotCount][8][2] = {};
    lv_obj_t *ha_slot_symbol_labels[kHaSlotCount] = {};
    lv_obj_t *ha_slot_value_labels[kHaSlotCount] = {};

    // Clock hands & center dot (drawn on top of complications)
    lv_obj_t *hour_hand = nullptr;
    lv_obj_t *minute_hand = nullptr;
    lv_obj_t *second_hand = nullptr;
    lv_obj_t *center_dot = nullptr;
    lv_point_t hour_points[2] = {};
    lv_point_t minute_points[2] = {};
    lv_point_t second_points[2] = {};

    int last_second = -1;
};

extern ClockFaceUi master_clock_ui;
extern ClockFaceUi screensaver_clock_ui;

// Shared clock face lifecycle & rendering
void createClockFaceUi(
    ClockFaceUi &clock_ui,
    lv_obj_t *parent,
    lv_coord_t face_size,
    bool dimmed_hands,
    lv_event_cb_t face_event_cb);
void setClockHandPoints(lv_point_t points[2], float angle_deg, lv_coord_t cx, lv_coord_t cy, lv_coord_t length, lv_coord_t tail);
void applyClockFaceAccentColor(ClockFaceUi &clock_ui, lv_color_t color);
void setClockFaceWeatherGlyph(ClockFaceUi &clock_ui, WeatherGlyph glyph);
void updateClockFace(ClockFaceUi &clock_ui, bool force, bool allow_ha);

void updateMasterClockAppearance();
void updateMasterClockMode();
void updateMasterClock(bool force);
void updateScreensaverClock(bool force);
void refreshAllClockFaces(bool force);
void applyClockAccentColor(lv_color_t color);
bool isBigSwitchOn();

// Clock / standby settings
void applyPixelShiftSetting(bool enabled, bool persist);
void applyClockButtonSetting(bool enabled, bool persist);
void applyStandbyModeSetting(StandbyMode mode, bool persist);
void applyStandbyIdleSetting(uint32_t idle_ms, bool persist);
void applyStandbyBrightnessSetting(int brightness, bool persist);
void refreshStandbyPresentation();
void syncScreen2IdleTimer();

// Standby / OLED protection
void enterStandby();
void exitStandby(bool user_wake);
void applyPixelShiftOffset(int shift_x, int shift_y);
void updateOledProtection();
void screensaver_overlay_event_handler(lv_event_t *e);
