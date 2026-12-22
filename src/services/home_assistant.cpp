#include "home_assistant.h"

#include <ESPmDNS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <math.h>

#include <atomic>
#include <memory>

#include "app_utils.h"

namespace {

constexpr const char *kHaNvsNamespace = "ha_cfg";
constexpr uint32_t kHaConnectTimeoutMs = 3500;
constexpr uint32_t kHaTotalRequestTimeoutMs = 7000;
constexpr uint32_t kHaMdnsQueryTimeoutMs = 1500;
constexpr uint32_t kHaIpCacheTtlMs = 5UL * 60UL * 1000UL;
constexpr uint32_t kHaPeerFinWaitMs = 150;
constexpr uint32_t kHaRetryDelayMs = 15000;
constexpr uint32_t kHaIdleWaitMs = 2000;
constexpr uint32_t kHaTaskStackSize = 10240;
constexpr UBaseType_t kHaTaskPriority = 1;
constexpr BaseType_t kHaTaskCore = 0;
constexpr size_t kHaMaxResponseBytes = 2048;

SemaphoreHandle_t ha_mutex = nullptr;
SemaphoreHandle_t ha_fetch_mutex = nullptr;
TaskHandle_t ha_task_handle = nullptr;

std::atomic<uint32_t> ha_revision{0};

HaConfig ha_config;
HaSnapshot ha_snapshot;
bool ha_initialized = false;

// Cached IP resolution (protected by ha_fetch_mutex)
String cached_host;
IPAddress cached_ip(static_cast<uint32_t>(0));
unsigned long cached_ip_ms = 0;

struct ParsedHaUrl {
    bool valid = false;
    bool use_https = false;
    String host;
    uint16_t port = 80;
    String path;
};

void ensureHaMutexes()
{
    if (!ha_mutex) {
        ha_mutex = xSemaphoreCreateMutex();
    }
    if (!ha_fetch_mutex) {
        ha_fetch_mutex = xSemaphoreCreateMutex();
    }
}

void applyDefaultSlotIcons(HaConfig &cfg)
{
    cfg.slots[0].icon = HaIconKind::Sun;
    cfg.slots[1].icon = HaIconKind::Home;
    cfg.slots[2].icon = HaIconKind::Battery;
}

bool parseHaBaseUrl(const String &base_url, ParsedHaUrl &out)
{
    out = ParsedHaUrl{};
    String url = base_url;
    url.trim();

    if (url.startsWith("https://")) {
        out.use_https = true;
        out.port = 443;
        url.remove(0, 8);
    } else if (url.startsWith("http://")) {
        out.use_https = false;
        out.port = 80;
        url.remove(0, 7);
    } else {
        return false;
    }

    int path_pos = url.indexOf('/');
    String host_port;
    if (path_pos >= 0) {
        host_port = url.substring(0, path_pos);
        out.path = url.substring(path_pos);
    } else {
        host_port = url;
        out.path = "";
    }

    while (out.path.endsWith("/")) {
        out.path.remove(out.path.length() - 1);
    }
    out.path += "/api/template";

    int colon_pos = host_port.lastIndexOf(':');
    if (colon_pos >= 0) {
        out.host = host_port.substring(0, colon_pos);
        const String port_str = host_port.substring(colon_pos + 1);
        const long parsed_port = port_str.toInt();
        if (parsed_port <= 0 || parsed_port > 65535) {
            return false;
        }
        out.port = static_cast<uint16_t>(parsed_port);
    } else {
        out.host = host_port;
    }

    out.host.trim();
    out.valid = out.host.length() > 0;
    return out.valid;
}

bool isValidIp(const IPAddress &ip)
{
    return ip != IPAddress(static_cast<uint32_t>(0))
        && ip != IPAddress(static_cast<uint32_t>(INADDR_NONE));
}

void invalidateResolvedIpCache()
{
    cached_host = "";
    cached_ip = IPAddress(static_cast<uint32_t>(0));
    cached_ip_ms = 0;
}

bool resolveHaHost(const String &host, bool force_refresh, IPAddress &out_ip, bool &used_cache)
{
    used_cache = false;
    out_ip = IPAddress(static_cast<uint32_t>(0));

    // Direct IPv4 literal — zero DNS/mDNS overhead
    if (out_ip.fromString(host)) {
        return isValidIp(out_ip);
    }

    const unsigned long now = millis();
    const bool has_cached_for_host = (cached_host == host) && isValidIp(cached_ip);
    const bool cache_fresh = has_cached_for_host && (now - cached_ip_ms) < kHaIpCacheTtlMs;

    if (!force_refresh && cache_fresh) {
        out_ip = cached_ip;
        used_cache = true;
        return true;
    }

    String lower_host = host;
    lower_host.toLowerCase();

    IPAddress resolved(static_cast<uint32_t>(0));
    if (lower_host.endsWith(".local")) {
        // Resolve .local directly via mDNS first (HomeSpan already starts MDNS)
        String mdns_name = host.substring(0, host.length() - 6);
        if (mdns_name.length() > 0) {
            resolved = MDNS.queryHost(mdns_name.c_str(), kHaMdnsQueryTimeoutMs);
        }
        if (!isValidIp(resolved)) {
            WiFi.hostByName(host.c_str(), resolved);
        }
    } else {
        WiFi.hostByName(host.c_str(), resolved);
    }

    if (isValidIp(resolved)) {
        cached_host = host;
        cached_ip = resolved;
        cached_ip_ms = now;
        out_ip = resolved;
        return true;
    }

    // Transient DNS/mDNS hiccup: fall back to last-known IP for this host
    if (!force_refresh && has_cached_for_host) {
        out_ip = cached_ip;
        used_cache = true;
        return true;
    }

    return false;
}

bool isPeerClosedPlainSocket(WiFiClient &client)
{
    const int sock = client.fd();
    if (sock < 0) {
        return true;
    }
    uint8_t dummy = 0;
    const int res = recv(sock, &dummy, 1, MSG_DONTWAIT | MSG_PEEK);
    if (res == 0) {
        return true; // Peer sent clean TCP FIN (CLOSE_WAIT)
    }
    if (res < 0 && errno != EWOULDBLOCK && errno != EAGAIN) {
        return true; // Socket error / reset
    }
    return false;
}

bool readByteWithDeadline(Client &client, WiFiClient *plain_ptr, unsigned long start_ms, char &ch, bool &eof)
{
    eof = false;
    while ((millis() - start_ms) < kHaTotalRequestTimeoutMs) {
        if (client.available() > 0) {
            const int c = client.read();
            if (c >= 0) {
                ch = static_cast<char>(c);
                return true;
            }
        }
        if (plain_ptr) {
            if (isPeerClosedPlainSocket(*plain_ptr)) {
                eof = true;
                return false;
            }
        } else if (!client.connected()) {
            eof = true;
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return false;
}

bool readLineWithDeadline(Client &client, WiFiClient *plain_ptr, unsigned long start_ms, String &line, bool &eof)
{
    line = "";
    eof = false;
    char ch = 0;
    while (readByteWithDeadline(client, plain_ptr, start_ms, ch, eof)) {
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            return true;
        }
        if (line.length() < 512) {
            line += ch;
        }
    }
    return line.length() > 0;
}

bool readExactBytesWithDeadline(
    Client &client,
    WiFiClient *plain_ptr,
    unsigned long start_ms,
    size_t target_len,
    String &out_body,
    size_t max_store)
{
    size_t remaining = target_len;
    uint8_t buf[256];

    while (remaining > 0 && (millis() - start_ms) < kHaTotalRequestTimeoutMs) {
        const int avail = client.available();
        if (avail > 0) {
            const size_t to_read = min(remaining, min(static_cast<size_t>(avail), sizeof(buf)));
            const int got = client.read(buf, to_read);
            if (got > 0) {
                const size_t n = static_cast<size_t>(got);
                for (size_t i = 0; i < n && out_body.length() < max_store; ++i) {
                    out_body += static_cast<char>(buf[i]);
                }
                remaining -= n;
                continue;
            }
        }
        if (plain_ptr) {
            if (isPeerClosedPlainSocket(*plain_ptr)) {
                break;
            }
        } else if (!client.connected()) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return remaining == 0;
}

void waitForServerFinAndClose(Client &client, WiFiClient *plain_ptr)
{
    // Because ESP32 LwIP has CONFIG_LWIP_SO_LINGER disabled and only 16 sockets,
    // waiting briefly for Home Assistant's TCP FIN (Connection: close) ensures
    // the server enters TIME_WAIT instead of the ESP32 holding the PCB for 120s.
    const unsigned long wait_start = millis();
    uint8_t drain[64];
    while ((millis() - wait_start) < kHaPeerFinWaitMs) {
        while (client.available() > 0) {
            if (client.read(drain, sizeof(drain)) <= 0) {
                break;
            }
        }
        if (plain_ptr) {
            if (isPeerClosedPlainSocket(*plain_ptr)) {
                break;
            }
        } else if (!client.connected()) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    client.stop();
}

bool performHaHttpPostOnce(
    const ParsedHaUrl &url,
    const IPAddress &target_ip,
    const String &token,
    const String &request_body,
    int &http_status,
    String &response_body,
    String &error_message,
    bool &connect_failed)
{
    http_status = 0;
    response_body = "";
    error_message = "";
    connect_failed = false;

    const unsigned long start_ms = millis();

    WiFiClient plain_client;
    std::unique_ptr<WiFiClientSecure> secure_client;
    Client *active_client = nullptr;
    WiFiClient *plain_ptr = nullptr;

    bool connected_ok = false;
    if (url.use_https) {
        secure_client.reset(new WiFiClientSecure());
        if (!secure_client) {
            error_message = "Out of memory for TLS client.";
            return false;
        }
        secure_client->setInsecure();
        secure_client->setConnectionTimeout(kHaConnectTimeoutMs);
        secure_client->setHandshakeTimeout(5);
        secure_client->setTimeout(3000);
        connected_ok = secure_client->connect(
                           target_ip,
                           url.port,
                           url.host.c_str(),
                           nullptr,
                           nullptr,
                           nullptr) == 1;
        active_client = secure_client.get();
    } else {
        plain_client.setConnectionTimeout(kHaConnectTimeoutMs);
        plain_client.setTimeout(3000);
        connected_ok = plain_client.connect(target_ip, url.port, kHaConnectTimeoutMs) == 1;
        active_client = &plain_client;
        plain_ptr = &plain_client;
    }

    if (!connected_ok) {
        connect_failed = true;
        error_message = String("Connection refused/timeout (") + target_ip.toString() + ":" + String(url.port) + ").";
        active_client->stop();
        return false;
    }

    // Build and write complete HTTP/1.1 request
    String request;
    request.reserve(url.path.length() + url.host.length() + token.length() + request_body.length() + 192);
    request += "POST ";
    request += url.path;
    request += " HTTP/1.1\r\nHost: ";
    request += url.host;
    if ((!url.use_https && url.port != 80) || (url.use_https && url.port != 443)) {
        request += ":";
        request += String(url.port);
    }
    request += "\r\nUser-Agent: HOMEsmthng/1.0\r\nAuthorization: Bearer ";
    request += token;
    request += "\r\nContent-Type: application/json\r\nContent-Length: ";
    request += String(request_body.length());
    request += "\r\nConnection: close\r\n\r\n";
    request += request_body;

    const uint8_t *raw = reinterpret_cast<const uint8_t *>(request.c_str());
    size_t total_len = request.length();
    size_t sent = 0;
    while (sent < total_len && (millis() - start_ms) < kHaTotalRequestTimeoutMs) {
        const size_t n = active_client->write(raw + sent, total_len - sent);
        if (n == 0) {
            if (plain_ptr && isPeerClosedPlainSocket(*plain_ptr)) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        sent += n;
    }
    if (sent != total_len) {
        error_message = "Failed to send HTTP request.";
        active_client->stop();
        return false;
    }

    // Read HTTP status line
    String status_line;
    bool eof = false;
    if (!readLineWithDeadline(*active_client, plain_ptr, start_ms, status_line, eof)) {
        error_message = eof ? "Connection closed before HTTP response." : "Timeout waiting for HA response.";
        active_client->stop();
        return false;
    }

    const int first_space = status_line.indexOf(' ');
    if (first_space < 0) {
        error_message = "Invalid HTTP response from HA.";
        active_client->stop();
        return false;
    }
    const int second_space = status_line.indexOf(' ', first_space + 1);
    const String code_str = (second_space > first_space)
                                ? status_line.substring(first_space + 1, second_space)
                                : status_line.substring(first_space + 1);
    http_status = code_str.toInt();

    // Read response headers
    int content_length = -1;
    bool chunked = false;
    String header_line;
    while (true) {
        if (!readLineWithDeadline(*active_client, plain_ptr, start_ms, header_line, eof)) {
            if (eof) {
                break;
            }
            error_message = "Timeout reading HTTP headers.";
            active_client->stop();
            return false;
        }
        if (header_line.length() == 0) {
            break; // End of headers
        }
        const int colon = header_line.indexOf(':');
        if (colon > 0) {
            String key = header_line.substring(0, colon);
            String val = header_line.substring(colon + 1);
            key.trim();
            val.trim();
            if (key.equalsIgnoreCase("Content-Length")) {
                content_length = val.toInt();
            } else if (key.equalsIgnoreCase("Transfer-Encoding")) {
                val.toLowerCase();
                if (val.indexOf("chunked") >= 0) {
                    chunked = true;
                }
            }
        }
    }

    // Read response body with strict wall-clock deadline
    response_body.reserve(256);
    bool body_ok = false;

    if (chunked) {
        body_ok = true;
        while ((millis() - start_ms) < kHaTotalRequestTimeoutMs) {
            String size_line;
            if (!readLineWithDeadline(*active_client, plain_ptr, start_ms, size_line, eof)) {
                body_ok = false;
                break;
            }
            const int semi = size_line.indexOf(';');
            if (semi >= 0) {
                size_line = size_line.substring(0, semi);
            }
            size_line.trim();
            if (size_line.isEmpty()) {
                continue;
            }
            const unsigned long chunk_len = strtoul(size_line.c_str(), nullptr, 16);
            if (chunk_len == 0) {
                // Consume trailing CRLF if present
                String trailer;
                readLineWithDeadline(*active_client, plain_ptr, start_ms, trailer, eof);
                break;
            }
            if (!readExactBytesWithDeadline(
                    *active_client,
                    plain_ptr,
                    start_ms,
                    static_cast<size_t>(chunk_len),
                    response_body,
                    kHaMaxResponseBytes)) {
                body_ok = false;
                break;
            }
            // Consume chunk trailing CRLF
            String crlf;
            readLineWithDeadline(*active_client, plain_ptr, start_ms, crlf, eof);
        }
    } else if (content_length >= 0) {
        body_ok = readExactBytesWithDeadline(
            *active_client,
            plain_ptr,
            start_ms,
            static_cast<size_t>(content_length),
            response_body,
            kHaMaxResponseBytes);
    } else {
        // Read until peer FIN or deadline
        uint8_t buf[256];
        while ((millis() - start_ms) < kHaTotalRequestTimeoutMs) {
            const int avail = active_client->available();
            if (avail > 0) {
                const int got = active_client->read(buf, min(static_cast<size_t>(avail), sizeof(buf)));
                if (got > 0) {
                    for (int i = 0; i < got && response_body.length() < kHaMaxResponseBytes; ++i) {
                        response_body += static_cast<char>(buf[i]);
                    }
                    continue;
                }
            }
            if (plain_ptr) {
                if (isPeerClosedPlainSocket(*plain_ptr)) {
                    body_ok = true;
                    break;
                }
            } else if (!active_client->connected()) {
                body_ok = true;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }

    waitForServerFinAndClose(*active_client, plain_ptr);

    if (!body_ok) {
        error_message = "Timeout/incomplete HTTP body from HA.";
        return false;
    }

    return true;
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

    ParsedHaUrl parsed_url;
    if (!parseHaBaseUrl(cfg.base_url, parsed_url)) {
        error_message = "Invalid Home Assistant URL.";
        return false;
    }

    ensureHaMutexes();
    if (xSemaphoreTake(ha_fetch_mutex, pdMS_TO_TICKS(kHaTotalRequestTimeoutMs + 1000)) != pdTRUE) {
        error_message = "Another Home Assistant request is in progress.";
        return false;
    }

    IPAddress target_ip(static_cast<uint32_t>(0));
    bool used_cache = false;
    if (!resolveHaHost(parsed_url.host, false, target_ip, used_cache)) {
        xSemaphoreGive(ha_fetch_mutex);
        error_message = String("Cannot resolve host '") + parsed_url.host + "' (try using HA IP address).";
        return false;
    }

    const String request_body = buildTemplateRequestBody(cfg);
    int status = 0;
    String payload;
    bool connect_failed = false;
    bool transport_ok = performHaHttpPostOnce(
        parsed_url,
        target_ip,
        cfg.token,
        request_body,
        status,
        payload,
        error_message,
        connect_failed);

    // If a cached IP failed to connect (e.g. DHCP lease changed), re-resolve once and retry
    if (!transport_ok && connect_failed && used_cache) {
        invalidateResolvedIpCache();
        IPAddress fresh_ip(static_cast<uint32_t>(0));
        bool fresh_cache = false;
        if (resolveHaHost(parsed_url.host, true, fresh_ip, fresh_cache) && fresh_ip != target_ip) {
            target_ip = fresh_ip;
            transport_ok = performHaHttpPostOnce(
                parsed_url,
                target_ip,
                cfg.token,
                request_body,
                status,
                payload,
                error_message,
                connect_failed);
        }
    }

    xSemaphoreGive(ha_fetch_mutex);

    out_snapshot.resolved_ip = target_ip.toString();

    if (!transport_ok) {
        return false;
    }

    if (status != 200) {
        if (status == 401) {
            error_message = "HTTP 401: Invalid access token.";
        } else if (status == 404) {
            error_message = "HTTP 404: /api/template not found (check HA URL).";
        } else if (status == 400) {
            error_message = "HTTP 400: Template rejected (check entity IDs).";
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
    ha_snapshot.revision = ha_revision.fetch_add(1, std::memory_order_acq_rel) + 1;
}

void expireStaleValuesLocked(unsigned long now, const String &reason)
{
    if (!ha_snapshot.has_any_valid) {
        return;
    }
    if (ha_snapshot.last_success_ms == 0 || (now - ha_snapshot.last_success_ms) >= kHaStaleTimeoutMs) {
        for (int i = 0; i < kHaSlotCount; ++i) {
            ha_snapshot.slots[i].valid = false;
            ha_snapshot.slots[i].has_numeric = false;
            ha_snapshot.slots[i].display_text = ha_snapshot.slots[i].configured ? "--" : "";
        }
        ha_snapshot.has_any_valid = false;
        if (reason.length() > 0) {
            ha_snapshot.last_error = reason;
        }
        syncSnapshotMetadataLocked();
    }
}

void applyFetchResult(bool success, const HaSnapshot &fetched, const String &error_message)
{
    ensureHaMutexes();
    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }

    const unsigned long now = millis();
    ha_snapshot.last_attempt_ms = now;
    if (fetched.resolved_ip.length() > 0) {
        ha_snapshot.resolved_ip = fetched.resolved_ip;
    }

    if (success) {
        const bool recovered = ha_snapshot.consecutive_failures > 0 || ha_snapshot.total_success_count == 0;
        for (int i = 0; i < kHaSlotCount; ++i) {
            ha_snapshot.slots[i] = fetched.slots[i];
        }
        ha_snapshot.has_any_valid = fetched.has_any_valid;
        ha_snapshot.last_fetch_ok = true;
        ha_snapshot.last_success_ms = now;
        ha_snapshot.consecutive_failures = 0;
        ha_snapshot.total_success_count++;
        ha_snapshot.last_error = fetched.last_error;

        if (recovered) {
            Serial.printf("[HA] Connected (%s)\n", ha_snapshot.resolved_ip.c_str());
        }
    } else {
        ha_snapshot.last_fetch_ok = false;
        ha_snapshot.consecutive_failures++;
        ha_snapshot.last_error = error_message;

        if (ha_snapshot.consecutive_failures == 1 || (ha_snapshot.consecutive_failures % 10U) == 0U) {
            Serial.printf(
                "[HA] Fetch failed (#%lu): %s\n",
                static_cast<unsigned long>(ha_snapshot.consecutive_failures),
                error_message.c_str());
        }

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
    bool was_wifi_connected = false;

    for (;;) {
        const HaConfig cfg = getHomeAssistantConfig();
        const bool wifi_connected = (WiFi.status() == WL_CONNECTED);

        if (wifi_connected && !was_wifi_connected) {
            // Wi-Fi just reconnected — poll immediately instead of waiting for old timer
            last_fetch_ms = 0;
        }
        was_wifi_connected = wifi_connected;

        const bool can_poll = cfg.enabled && isHomeAssistantConfigured(cfg) && wifi_connected;

        if (!can_poll) {
            if (cfg.enabled && isHomeAssistantConfigured(cfg) && !wifi_connected) {
                ensureHaMutexes();
                if (xSemaphoreTake(ha_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                    expireStaleValuesLocked(millis(), "Wi-Fi disconnected.");
                    xSemaphoreGive(ha_mutex);
                }
            }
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
    ensureHaMutexes();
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
    ensureHaMutexes();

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

    ensureHaMutexes();
    if (xSemaphoreTake(ha_fetch_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
        invalidateResolvedIpCache();
        xSemaphoreGive(ha_fetch_mutex);
    }

    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) == pdTRUE) {
        ha_snapshot.last_fetch_ok = false;
        ha_snapshot.consecutive_failures = 0;
        ha_snapshot.total_success_count = 0;
        ha_snapshot.last_success_ms = 0;
        ha_snapshot.last_attempt_ms = 0;
        ha_snapshot.resolved_ip = "";
        ha_snapshot.last_error = "";
        ha_snapshot.has_any_valid = false;
        for (int i = 0; i < kHaSlotCount; ++i) {
            ha_snapshot.slots[i] = HaSlotValue{};
            ha_snapshot.slots[i].icon = fresh.slots[i].icon;
        }
        ha_snapshot.revision = ha_revision.fetch_add(1, std::memory_order_acq_rel) + 1;
        xSemaphoreGive(ha_mutex);
    }
}

HaConfig getHomeAssistantConfig()
{
    initHomeAssistantService();
    ensureHaMutexes();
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
    ensureHaMutexes();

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

    if (xSemaphoreTake(ha_fetch_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
        invalidateResolvedIpCache();
        xSemaphoreGive(ha_fetch_mutex);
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
    ensureHaMutexes();
    HaSnapshot copy;
    if (xSemaphoreTake(ha_mutex, portMAX_DELAY) == pdTRUE) {
        copy = ha_snapshot;
        xSemaphoreGive(ha_mutex);
    }
    return copy;
}

uint32_t getHomeAssistantRevision()
{
    return ha_revision.load(std::memory_order_acquire);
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
