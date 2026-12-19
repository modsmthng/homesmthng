#include "home_assistant.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <math.h>

#include "app_utils.h"

namespace {

constexpr const char *kHaNvsNamespace = "ha_cfg";
constexpr uint32_t kHaHttpTimeoutMs = 3500;
constexpr uint32_t kHaRetryDelayMs = 15000;
constexpr uint32_t kHaIdleWaitMs = 2000;
constexpr uint32_t kHaTaskStackSize = 8192;
constexpr UBaseType_t kHaTaskPriority = 1;
constexpr BaseType_t kHaTaskCore = 0;

SemaphoreHandle_t ha_mutex = nullptr;
TaskHandle_t ha_task_handle = nullptr;

HaConfig ha_config;
HaSnapshot ha_snapshot;
bool ha_initialized = false;

void ensureHaMutex()
{
    if (!ha_mutex) {
        ha_mutex = xSemaphoreCreateMutex();
    }
}

void applyDefaultSlotIcons(HaConfig &cfg)
{
    cfg.slots[0].icon = HaIconKind::Sun;
    cfg.slots[1].icon = HaIconKind::Home;
    cfg.slots[2].icon = HaIconKind::Battery;
}

bool extractJsonStringFlexible(const String &json, const char *key, String &out)
{
    const String key_token = String("\"") + key + "\"";
    int pos = json.indexOf(key_token);
    if (pos < 0) {
        return false;
    }

    pos += key_token.length();
    while (pos < json.length() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
        ++pos;
    }
    if (pos >= json.length() || json[pos] != ':') {
        return false;
    }
    ++pos;
    while (pos < json.length() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
        ++pos;
    }
    if (pos >= json.length()) {
        return false;
    }

    if (json.substring(pos, pos + 4) == "null") {
        out = "";
        return true;
    }

    if (json[pos] != '"') {
        return false;
    }
    ++pos;

    String parsed;
    parsed.reserve(32);
    bool escape = false;

    for (int i = pos; i < json.length(); ++i) {
        const char c = json[i];
        if (escape) {
            switch (c) {
            case '"':
            case '\\':
            case '/':
                parsed += c;
                break;
            case 'b':
                parsed += '\b';
                break;
            case 'f':
                parsed += '\f';
                break;
            case 'n':
                parsed += '\n';
                break;
            case 'r':
                parsed += '\r';
                break;
            case 't':
                parsed += '\t';
                break;
            case 'u':
                if (i + 4 < json.length()) {
                    const String hex_str = json.substring(i + 1, i + 5);
                    char *end_ptr = nullptr;
                    const unsigned long codepoint = strtoul(hex_str.c_str(), &end_ptr, 16);
                    if (end_ptr && *end_ptr == '\0') {
                        if (codepoint < 0x80UL) {
                            parsed += static_cast<char>(codepoint);
                        } else if (codepoint < 0x800UL) {
                            parsed += static_cast<char>(0xC0UL | (codepoint >> 6));
                            parsed += static_cast<char>(0x80UL | (codepoint & 0x3FUL));
                        } else {
                            parsed += static_cast<char>(0xE0UL | (codepoint >> 12));
                            parsed += static_cast<char>(0x80UL | ((codepoint >> 6) & 0x3FUL));
                            parsed += static_cast<char>(0x80UL | (codepoint & 0x3FUL));
                        }
                        i += 4;
                    }
                }
                break;
            default:
                parsed += c;
                break;
            }
            escape = false;
            continue;
        }

        if (c == '\\') {
            escape = true;
            continue;
        }

        if (c == '"') {
            out = parsed;
            return true;
        }

        parsed += c;
    }

    return false;
}

bool isUnavailableState(const String &raw)
{
    String lower = raw;
    lower.trim();
    lower.toLowerCase();
    return lower.isEmpty() || lower == "unknown" || lower == "unavailable" || lower == "none" || lower == "null";
}

String formatHaSlotValue(const String &raw_state, const String &unit, bool &has_numeric, float &numeric_value)
{
    has_numeric = false;
    numeric_value = 0.0f;

    String trimmed = raw_state;
    trimmed.trim();

    String clean_unit = unit;
    clean_unit.trim();

    float parsed = 0.0f;
    if (parseFloatParameter(trimmed, parsed) && isfinite(parsed)) {
        has_numeric = true;
        numeric_value = parsed;

        const bool integer_unit =
            clean_unit.equalsIgnoreCase("W") ||
            clean_unit == "%" ||
            clean_unit.equalsIgnoreCase("Wh") ||
            clean_unit.equalsIgnoreCase("VA") ||
            clean_unit.equalsIgnoreCase("ppm") ||
            clean_unit.equalsIgnoreCase("lx");

        char num_buf[24] = {};
        if (integer_unit || fabsf(parsed) >= 100.0f || fabsf(parsed - roundf(parsed)) < 0.05f) {
            snprintf(num_buf, sizeof(num_buf), "%ld", lroundf(parsed));
        } else {
            snprintf(num_buf, sizeof(num_buf), "%.1f", parsed);
        }

        String formatted(num_buf);
        if (clean_unit.length() > 0) {
            formatted += clean_unit;
        }
        return formatted;
    }

    // Non-numeric text state (keep compact for watch face)
    if (trimmed.length() > 10) {
        trimmed = trimmed.substring(0, 10);
    }
    if (clean_unit.length() > 0) {
        trimmed += clean_unit;
    }
    return trimmed;
}

String buildTemplateRequestBody(const HaConfig &cfg)
{
    String tpl = "{";
    bool first = true;
    for (int i = 0; i < kHaSlotCount; ++i) {
        const String entity = sanitizeHaEntityId(cfg.slots[i].entity_id);
        if (entity.isEmpty()) {
            continue;
        }
        if (!first) {
            tpl += ",";
        }
        first = false;
        tpl += "\"v";
        tpl += String(i);
        tpl += "\":{{ states('";
        tpl += entity;
        tpl += "') | tojson }},\"u";
        tpl += String(i);
        tpl += "\":{{ state_attr('";
        tpl += entity;
        tpl += "', 'unit_of_measurement') | default('', true) | tojson }}";
    }
    tpl += "}";

    String body = "{\"template\":\"";
    body += jsonEscape(tpl);
    body += "\"}";
    return body;
}

bool executeHaFetch(const HaConfig &cfg, HaSnapshot &out_snapshot, String &error_message)
{
    error_message = "";

    if (WiFi.status() != WL_CONNECTED) {
        error_message = "Wi-Fi not connected.";
        return false;
    }

    if (!isHomeAssistantConfigured(cfg)) {
        error_message = "Enter Home Assistant URL, access token and at least one entity ID.";
        return false;
    }

    const String endpoint = cfg.base_url + "/api/template";
    const String request_body = buildTemplateRequestBody(cfg);
    const String auth_header = String("Bearer ") + cfg.token;
    const bool use_https = endpoint.startsWith("https://");

    HTTPClient http;
    http.setTimeout(kHaHttpTimeoutMs);
    http.setReuse(false);

    WiFiClient plain_client;
    WiFiClientSecure secure_client;
    bool began = false;

    if (use_https) {
        secure_client.setInsecure();
        began = http.begin(secure_client, endpoint);
    } else {
        began = http.begin(plain_client, endpoint);
    }

    if (!began) {
        error_message = "Unable to initialize HTTP client for URL.";
        return false;
    }

    http.addHeader("Authorization", auth_header);
    http.addHeader("Content-Type", "application/json");

    const int status = http.POST(request_body);
    String payload;
    if (status == HTTP_CODE_OK) {
        payload = http.getString();
    }
    http.end();

    if (status != HTTP_CODE_OK) {
        if (status == 401) {
            error_message = "HTTP 401: Invalid access token.";
        } else if (status == 404) {
            error_message = "HTTP 404: /api/template not found (check HA URL).";
        } else if (status == 400) {
            error_message = "HTTP 400: Template rejected (check entity IDs).";
        } else if (status < 0) {
            error_message = String("Connection failed: ") + HTTPClient::errorToString(status);
        } else {
            error_message = String("HTTP error ") + String(status);
        }
        return false;
    }

    bool any_valid = false;
    for (int i = 0; i < kHaSlotCount; ++i) {
        HaSlotValue slot_val;
        slot_val.icon = cfg.slots[i].icon;
        const String entity = sanitizeHaEntityId(cfg.slots[i].entity_id);
        slot_val.configured = !entity.isEmpty();

        if (!slot_val.configured) {
            out_snapshot.slots[i] = slot_val;
            continue;
        }

        const String val_key = String("v") + String(i);
        const String unit_key = String("u") + String(i);
        String raw_state;
        String ha_unit;
        const bool got_val = extractJsonStringFlexible(payload, val_key.c_str(), raw_state);
        extractJsonStringFlexible(payload, unit_key.c_str(), ha_unit);

        slot_val.raw_state = raw_state;
        slot_val.unit = cfg.slots[i].unit_override.length() > 0 ? cfg.slots[i].unit_override : ha_unit;

        if (got_val && !isUnavailableState(raw_state)) {
            slot_val.display_text = formatHaSlotValue(raw_state, slot_val.unit, slot_val.has_numeric, slot_val.numeric_value);
            slot_val.valid = slot_val.display_text.length() > 0;
            if (slot_val.valid) {
                any_valid = true;
            }
        } else {
            slot_val.valid = false;
            slot_val.display_text = "--";
        }

        out_snapshot.slots[i] = slot_val;
    }

    out_snapshot.enabled = cfg.enabled;
    out_snapshot.configured = true;
    out_snapshot.show_on_clock_button = cfg.show_on_clock_button;
    out_snapshot.show_on_clock_saver = cfg.show_on_clock_saver;
    out_snapshot.slot3_as_ring = cfg.slot3_as_ring;
    out_snapshot.has_any_valid = any_valid;
    out_snapshot.last_fetch_ok = true;
    out_snapshot.last_error = any_valid ? String() : String("Connected, but all configured entities are unavailable/unknown.");
    return true;
}

void syncSnapshotMetadataLocked()
{
    ha_snapshot.enabled = ha_config.enabled;
    ha_snapshot.configured = isHomeAssistantConfigured(ha_config);
    ha_snapshot.show_on_clock_button = ha_config.show_on_clock_button;
    ha_snapshot.show_on_clock_saver = ha_config.show_on_clock_saver;
    ha_snapshot.slot3_as_ring = ha_config.slot3_as_ring;

    for (int i = 0; i < kHaSlotCount; ++i) {
        ha_snapshot.slots[i].icon = ha_config.slots[i].icon;
        const bool is_cfg = sanitizeHaEntityId(ha_config.slots[i].entity_id).length() > 0;
        ha_snapshot.slots[i].configured = is_cfg;
        if (!is_cfg) {
            ha_snapshot.slots[i].valid = false;
            ha_snapshot.slots[i].has_numeric = false;
            ha_snapshot.slots[i].numeric_value = 0.0f;
            ha_snapshot.slots[i].raw_state = "";
            ha_snapshot.slots[i].unit = "";
            ha_snapshot.slots[i].display_text = "";
        }
    }

    bool any_valid = false;
    for (int i = 0; i < kHaSlotCount; ++i) {
        if (ha_snapshot.slots[i].configured && ha_snapshot.slots[i].valid) {
            any_valid = true;
            break;
        }
    }
    ha_snapshot.has_any_valid = any_valid;
    ha_snapshot.revision++;
}

void applyFetchResult(bool success, const HaSnapshot &fetched, const String &error_message)
{
    ensureHaMutex();
    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }

    const unsigned long now = millis();
    ha_snapshot.last_attempt_ms = now;

    if (success) {
        for (int i = 0; i < kHaSlotCount; ++i) {
            ha_snapshot.slots[i] = fetched.slots[i];
        }
        ha_snapshot.has_any_valid = fetched.has_any_valid;
        ha_snapshot.last_fetch_ok = true;
        ha_snapshot.last_success_ms = now;
        ha_snapshot.last_error = fetched.last_error;
    } else {
        ha_snapshot.last_fetch_ok = false;
        ha_snapshot.last_error = error_message;

        // Keep last known values during short glitches, clear only after stale timeout
        if (ha_snapshot.last_success_ms == 0 || (now - ha_snapshot.last_success_ms) >= kHaStaleTimeoutMs) {
            for (int i = 0; i < kHaSlotCount; ++i) {
                ha_snapshot.slots[i].valid = false;
                ha_snapshot.slots[i].has_numeric = false;
                ha_snapshot.slots[i].display_text = ha_snapshot.slots[i].configured ? "--" : "";
            }
            ha_snapshot.has_any_valid = false;
        }
    }

    syncSnapshotMetadataLocked();
    xSemaphoreGive(ha_mutex);
}

void homeAssistantPollTask(void *)
{
    unsigned long last_fetch_ms = 0;
    bool last_fetch_succeeded = false;

    for (;;) {
        const HaConfig cfg = getHomeAssistantConfig();
        const bool can_poll = cfg.enabled && isHomeAssistantConfigured(cfg) && WiFi.status() == WL_CONNECTED;

        if (!can_poll) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kHaIdleWaitMs));
            continue;
        }

        const unsigned long now = millis();
        const uint32_t interval_ms = static_cast<uint32_t>(cfg.poll_interval_sec) * 1000UL;
        const uint32_t required_delay = last_fetch_succeeded ? interval_ms : min(interval_ms, kHaRetryDelayMs);

        if (last_fetch_ms != 0 && (now - last_fetch_ms) < required_delay) {
            const uint32_t remaining = required_delay - (now - last_fetch_ms);
            const uint32_t wait_ms = min(remaining, kHaIdleWaitMs);
            if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms)) > 0) {
                last_fetch_ms = 0; // Immediate refresh requested
            }
            continue;
        }

        HaSnapshot fetched;
        String error_msg;
        const bool ok = executeHaFetch(cfg, fetched, error_msg);
        applyFetchResult(ok, fetched, error_msg);

        last_fetch_ms = millis();
        last_fetch_succeeded = ok;
    }
}

} // namespace

const char *haIconLabel(HaIconKind icon)
{
    switch (icon) {
    case HaIconKind::Sun:
        return "Sun / Solar";
    case HaIconKind::Bolt:
        return "Bolt / Power";
    case HaIconKind::Home:
        return "Home / Grid";
    case HaIconKind::Battery:
        return "Battery / SOC";
    case HaIconKind::ArrowOut:
        return "Arrow / Feed-in";
    case HaIconKind::Power:
        return "Power";
    case HaIconKind::None:
    default:
        return "None";
    }
}

const char *haIconKey(HaIconKind icon)
{
    switch (icon) {
    case HaIconKind::Sun:
        return "sun";
    case HaIconKind::Bolt:
        return "bolt";
    case HaIconKind::Home:
        return "home";
    case HaIconKind::Battery:
        return "battery";
    case HaIconKind::ArrowOut:
        return "arrow";
    case HaIconKind::Power:
        return "power";
    case HaIconKind::None:
    default:
        return "none";
    }
}

HaIconKind parseHaIconKind(const String &key, HaIconKind fallback)
{
    String normalized = key;
    normalized.trim();
    normalized.toLowerCase();

    if (normalized == "sun") return HaIconKind::Sun;
    if (normalized == "bolt") return HaIconKind::Bolt;
    if (normalized == "home") return HaIconKind::Home;
    if (normalized == "battery") return HaIconKind::Battery;
    if (normalized == "arrow") return HaIconKind::ArrowOut;
    if (normalized == "power") return HaIconKind::Power;
    if (normalized == "none") return HaIconKind::None;
    return fallback;
}

String normalizeHaBaseUrl(const String &raw_url)
{
    String url = raw_url;
    url.trim();
    if (url.isEmpty()) {
        return String();
    }

    if (!url.startsWith("http://") && !url.startsWith("https://")) {
        url = String("http://") + url;
    }

    while (url.endsWith("/")) {
        url.remove(url.length() - 1);
    }

    return url;
}

String sanitizeHaEntityId(const String &raw_entity)
{
    String entity = raw_entity;
    entity.trim();
    entity.toLowerCase();

    String clean;
    clean.reserve(entity.length());
    for (size_t i = 0; i < entity.length(); ++i) {
        const char c = entity[i];
        const bool allowed =
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '_' || c == '.' || c == '-';
        if (allowed) {
            clean += c;
        }
    }
    return clean;
}

bool isHomeAssistantConfigured(const HaConfig &config)
{
    if (config.base_url.isEmpty() || config.token.isEmpty()) {
        return false;
    }
    for (int i = 0; i < kHaSlotCount; ++i) {
        if (!sanitizeHaEntityId(config.slots[i].entity_id).isEmpty()) {
            return true;
        }
    }
    return false;
}

void initHomeAssistantService()
{
    ensureHaMutex();
    if (ha_initialized) {
        return;
    }
    applyDefaultSlotIcons(ha_config);
    ha_initialized = true;
}

void startHomeAssistantPollingTask()
{
    initHomeAssistantService();
    if (ha_task_handle) {
        return;
    }

    xTaskCreatePinnedToCore(
        homeAssistantPollTask,
        "ha_poll",
        kHaTaskStackSize,
        nullptr,
        kHaTaskPriority,
        &ha_task_handle,
        kHaTaskCore);
}

void loadHomeAssistantSettingsFromNVS()
{
    initHomeAssistantService();
    ensureHaMutex();

    HaConfig loaded;
    applyDefaultSlotIcons(loaded);

    Preferences ha_prefs;
    if (ha_prefs.begin(kHaNvsNamespace, true)) {
        loaded.enabled = ha_prefs.getBool("enabled", false);
        loaded.show_on_clock_button = ha_prefs.getBool("show_btn", true);
        loaded.show_on_clock_saver = ha_prefs.getBool("show_sv", true);
        loaded.slot3_as_ring = ha_prefs.getBool("ring", true);
        loaded.poll_interval_sec = constrain(
            ha_prefs.getUShort("interval", kHaDefaultPollIntervalSec),
            kHaMinPollIntervalSec,
            kHaMaxPollIntervalSec);
        loaded.base_url = normalizeHaBaseUrl(ha_prefs.getString("url", ""));
        loaded.token = ha_prefs.getString("token", "");
        loaded.token.trim();

        for (int i = 0; i < kHaSlotCount; ++i) {
            char e_key[8];
            char i_key[8];
            char u_key[8];
            snprintf(e_key, sizeof(e_key), "e%d", i);
            snprintf(i_key, sizeof(i_key), "i%d", i);
            snprintf(u_key, sizeof(u_key), "u%d", i);

            loaded.slots[i].entity_id = sanitizeHaEntityId(ha_prefs.getString(e_key, ""));
            const uint8_t stored_icon = ha_prefs.getUChar(i_key, static_cast<uint8_t>(loaded.slots[i].icon));
            loaded.slots[i].icon = stored_icon <= static_cast<uint8_t>(HaIconKind::Power)
                                       ? static_cast<HaIconKind>(stored_icon)
                                       : loaded.slots[i].icon;
            loaded.slots[i].unit_override = ha_prefs.getString(u_key, "");
            loaded.slots[i].unit_override.trim();
        }
        ha_prefs.end();
    }

    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) == pdTRUE) {
        ha_config = loaded;
        syncSnapshotMetadataLocked();
        xSemaphoreGive(ha_mutex);
    }
}

void saveHomeAssistantSettingsToNVS()
{
    const HaConfig cfg = getHomeAssistantConfig();

    Preferences ha_prefs;
    if (!ha_prefs.begin(kHaNvsNamespace, false)) {
        return;
    }

    ha_prefs.putBool("enabled", cfg.enabled);
    ha_prefs.putBool("show_btn", cfg.show_on_clock_button);
    ha_prefs.putBool("show_sv", cfg.show_on_clock_saver);
    ha_prefs.putBool("ring", cfg.slot3_as_ring);
    ha_prefs.putUShort("interval", cfg.poll_interval_sec);
    ha_prefs.putString("url", cfg.base_url);
    ha_prefs.putString("token", cfg.token);

    for (int i = 0; i < kHaSlotCount; ++i) {
        char e_key[8];
        char i_key[8];
        char u_key[8];
        snprintf(e_key, sizeof(e_key), "e%d", i);
        snprintf(i_key, sizeof(i_key), "i%d", i);
        snprintf(u_key, sizeof(u_key), "u%d", i);

        ha_prefs.putString(e_key, cfg.slots[i].entity_id);
        ha_prefs.putUChar(i_key, static_cast<uint8_t>(cfg.slots[i].icon));
        ha_prefs.putString(u_key, cfg.slots[i].unit_override);
    }

    ha_prefs.end();
}

void resetHomeAssistantSettings(bool persist)
{
    HaConfig fresh;
    applyDefaultSlotIcons(fresh);
    setHomeAssistantConfig(fresh, persist);

    ensureHaMutex();
    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) == pdTRUE) {
        ha_snapshot.last_fetch_ok = false;
        ha_snapshot.last_success_ms = 0;
        ha_snapshot.last_attempt_ms = 0;
        ha_snapshot.last_error = "";
        ha_snapshot.has_any_valid = false;
        for (int i = 0; i < kHaSlotCount; ++i) {
            ha_snapshot.slots[i] = HaSlotValue{};
            ha_snapshot.slots[i].icon = fresh.slots[i].icon;
        }
        ha_snapshot.revision++;
        xSemaphoreGive(ha_mutex);
    }
}

HaConfig getHomeAssistantConfig()
{
    initHomeAssistantService();
    ensureHaMutex();
    HaConfig copy;
    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) == pdTRUE) {
        copy = ha_config;
        xSemaphoreGive(ha_mutex);
    }
    return copy;
}

void setHomeAssistantConfig(const HaConfig &config, bool persist)
{
    initHomeAssistantService();
    ensureHaMutex();

    HaConfig normalized = config;
    normalized.base_url = normalizeHaBaseUrl(normalized.base_url);
    normalized.token.trim();
    normalized.poll_interval_sec = constrain(
        normalized.poll_interval_sec,
        kHaMinPollIntervalSec,
        kHaMaxPollIntervalSec);
    for (int i = 0; i < kHaSlotCount; ++i) {
        normalized.slots[i].entity_id = sanitizeHaEntityId(normalized.slots[i].entity_id);
        normalized.slots[i].unit_override.trim();
        if (normalized.slots[i].unit_override.length() > 8) {
            normalized.slots[i].unit_override = normalized.slots[i].unit_override.substring(0, 8);
        }
    }

    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) == pdTRUE) {
        ha_config = normalized;
        syncSnapshotMetadataLocked();
        xSemaphoreGive(ha_mutex);
    }

    if (persist) {
        saveHomeAssistantSettingsToNVS();
    }

    requestHomeAssistantRefresh();
}

HaSnapshot getHomeAssistantSnapshot()
{
    initHomeAssistantService();
    ensureHaMutex();
    HaSnapshot copy;
    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) == pdTRUE) {
        copy = ha_snapshot;
        xSemaphoreGive(ha_mutex);
    }
    return copy;
}

uint32_t getHomeAssistantRevision()
{
    initHomeAssistantService();
    ensureHaMutex();
    uint32_t rev = 0;
    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) == pdTRUE) {
        rev = ha_snapshot.revision;
        xSemaphoreGive(ha_mutex);
    }
    return rev;
}

void requestHomeAssistantRefresh()
{
    if (ha_task_handle) {
        xTaskNotifyGive(ha_task_handle);
    }
}

bool testHomeAssistantNow(String &status_message)
{
    const HaConfig cfg = getHomeAssistantConfig();
    HaSnapshot fetched;
    String error_msg;
    const bool ok = executeHaFetch(cfg, fetched, error_msg);
    applyFetchResult(ok, fetched, error_msg);

    if (!ok) {
        status_message = error_msg;
        return false;
    }

    String summary = "Connected to Home Assistant. ";
    bool first = true;
    for (int i = 0; i < kHaSlotCount; ++i) {
        if (!fetched.slots[i].configured) {
            continue;
        }
        if (!first) {
            summary += " | ";
        }
        first = false;
        summary += "Slot ";
        summary += String(i + 1);
        summary += ": ";
        summary += fetched.slots[i].valid ? fetched.slots[i].display_text : String("unavailable");
    }
    status_message = summary;
    return true;
}

bool shouldShowHomeAssistantOnClockButton(const HaSnapshot &snapshot)
{
    return snapshot.enabled && snapshot.configured && snapshot.show_on_clock_button && snapshot.has_any_valid;
}

bool shouldShowHomeAssistantOnClockSaver(const HaSnapshot &snapshot)
{
    return snapshot.enabled && snapshot.configured && snapshot.show_on_clock_saver && snapshot.has_any_valid;
}
