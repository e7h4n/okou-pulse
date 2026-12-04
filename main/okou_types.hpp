// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#ifndef OKOU_API_ORIGIN_STR
#define OKOU_API_ORIGIN_STR "https://api.okou.ai"
#endif

#ifndef OKOU_OAUTH_CLIENT_ID_STR
#define OKOU_OAUTH_CLIENT_ID_STR "0Gi07VGzHfIoEJjk"
#endif

#ifndef OKOU_APP_VERSION_STR
#define OKOU_APP_VERSION_STR "0.1.16"
#endif

namespace okou {

using Json = nlohmann::json;

struct Config {
    std::string api_origin = OKOU_API_ORIGIN_STR;
    std::string oauth_issuer;
    std::string oauth_client_id = OKOU_OAUTH_CLIENT_ID_STR;
    std::string oauth_resource = std::string(OKOU_API_ORIGIN_STR) + "/mcp";
    std::string oauth_scope =
        "openid profile offline_access okou:subscription:read user:org:read";
    std::string data_dir = "/data";
    bool flip_180 = false;
    bool dual_ring = true;
    std::string esphub_stats_url;
    std::string esphub_cf_client_id;
    std::string esphub_cf_client_secret;
};

struct EspHubStats {
    bool configured = false;
    bool loaded = false;
    bool error = false;
    int online_count = 0;
    int total_things = 0;
};

struct Error {
    long status = 0;
    bool uncertain = false;
    int transport_err = 0;
    std::string message;
    std::string oauth_error = "none";
    std::string oauth_desc;

    bool ok() const {
        return message.empty();
    }

    bool is_transport() const {
        return !ok() && status == 0 && transport_err != 0;
    }
};

struct HttpResponse {
    long status = 0;
    std::string body;
    std::map<std::string, std::string> headers;
    int transport_err = 0;
    bool uncertain = false;
    std::string error;

    bool transport_ok() const {
        return error.empty() && transport_err == 0;
    }

    Error to_error() const {
        Error e;
        e.status = status;
        e.uncertain = uncertain;
        e.transport_err = transport_err;
        e.message = error;
        return e;
    }

    Json parse_json() const {
        return Json::parse(body, nullptr, false);
    }
};

inline std::string json_str(const Json &j, const char *key, std::string_view fallback = {}) {
    if (!j.is_object())
        return std::string(fallback);
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string())
        return std::string(fallback);
    return it->get<std::string>();
}

inline bool json_bool(const Json &j, const char *key, bool fallback = false) {
    if (!j.is_object())
        return fallback;
    const auto it = j.find(key);
    if (it == j.end() || !it->is_boolean())
        return fallback;
    return it->get<bool>();
}

inline int json_int(const Json &j, const char *key, int fallback = 0) {
    if (!j.is_object())
        return fallback;
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number_integer())
        return fallback;
    return it->get<int>();
}

struct Tokens {
    std::string access_token;
    std::string refresh_token;
    std::string user_id;
    std::int64_t expires_at = 0;

    bool valid() const {
        return !access_token.empty() && !user_id.empty();
    }
};

struct DeviceCode {
    std::string device_code;
    std::string user_code;
    std::string verification_uri;
    std::string verification_uri_complete;
    int interval = 5;
    int expires_in = 600;
    std::int64_t issued_mono_s = 0;
};

enum class PollState { pending, slow_down, authorized, denied, expired };

struct PollResult {
    PollState state = PollState::pending;
    Tokens tokens;
};

enum class ProviderKind { claude, codex, gemini, unknown };

struct QuotaWindow {
    bool present = false;
    float used_percent = 0.0f;
    float remaining_percent = 100.0f;
    std::int64_t reset_at_epoch = 0;
    std::int64_t window_seconds = 0;
};

struct SubscriptionInfo {
    std::string id;
    std::string raw_type;
    ProviderKind provider = ProviderKind::unknown;
    bool active = false;
    bool needs_reconnect = false;
    std::string email;
    std::string plan;
    QuotaWindow five_hour;
    QuotaWindow weekly;
    std::int64_t next_reset_epoch = 0;
    int reset_credits = -1;
};

struct SystemStatus {
    bool wifi_connected = false;
    int wifi_rssi = -100;
    int battery_percent = -1;
    float battery_voltage = 0.0f;
    bool charging = false;
    bool time_synced = false;
};

enum class ScreenMode {
    booting,
    login,
    dashboard,
    error_view
};

} // namespace okou
