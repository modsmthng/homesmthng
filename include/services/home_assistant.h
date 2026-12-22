#pragma once

#include <Arduino.h>
#include <stdint.h>

constexpr int kHaSlotCount = 3;
constexpr uint16_t kHaDefaultPollIntervalSec = 15;
constexpr uint16_t kHaMinPollIntervalSec = 5;
constexpr uint16_t kHaMaxPollIntervalSec = 3600;
constexpr uint32_t kHaStaleTimeoutMs = 5UL * 60UL * 1000UL;

enum class HaIconKind : uint8_t {
    None = 0,
    Sun = 1,
    Bolt = 2,
    Home = 3,
    Battery = 4,
    ArrowOut = 5,
    Power = 6,
};

struct HaSlotConfig {
    String entity_id;
    HaIconKind icon = HaIconKind::None;
    String unit_override;
};

struct HaConfig {
    bool enabled = false;
    bool show_on_clock_button = true;
    bool show_on_clock_saver = true;
    bool slot3_as_ring = true;
    uint16_t poll_interval_sec = kHaDefaultPollIntervalSec;
    String base_url;
    String token;
    HaSlotConfig slots[kHaSlotCount];
};

struct HaSlotValue {
    bool configured = false;
    bool valid = false;
    bool has_numeric = false;
    float numeric_value = 0.0f;
    String raw_state;
    String unit;
    String display_text;
    HaIconKind icon = HaIconKind::None;
};

struct HaSnapshot {
    bool enabled = false;
    bool configured = false;
    bool show_on_clock_button = true;
    bool show_on_clock_saver = true;
    bool slot3_as_ring = true;
    bool has_any_valid = false;
    bool last_fetch_ok = false;
    uint32_t revision = 0;
    uint32_t consecutive_failures = 0;
    uint32_t total_success_count = 0;
    unsigned long last_success_ms = 0;
    unsigned long last_attempt_ms = 0;
    String resolved_ip;
    String last_error;
    HaSlotValue slots[kHaSlotCount];
};

const char *haIconLabel(HaIconKind icon);
const char *haIconKey(HaIconKind icon);
HaIconKind parseHaIconKind(const String &key, HaIconKind fallback);
String normalizeHaBaseUrl(const String &raw_url);
String sanitizeHaEntityId(const String &raw_entity);

void initHomeAssistantService();
void startHomeAssistantPollingTask();
void loadHomeAssistantSettingsFromNVS();
void saveHomeAssistantSettingsToNVS();
void resetHomeAssistantSettings(bool persist);

HaConfig getHomeAssistantConfig();
void setHomeAssistantConfig(const HaConfig &config, bool persist);
HaSnapshot getHomeAssistantSnapshot();
uint32_t getHomeAssistantRevision();
void requestHomeAssistantRefresh();
bool testHomeAssistantNow(String &status_message);

bool isHomeAssistantConfigured(const HaConfig &config);
bool shouldShowHomeAssistantOnClockButton(const HaSnapshot &snapshot);
bool shouldShowHomeAssistantOnClockSaver(const HaSnapshot &snapshot);
