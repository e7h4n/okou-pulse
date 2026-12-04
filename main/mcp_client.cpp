// SPDX-License-Identifier: MIT
#include "mcp_client.hpp"
#include "esp_log.h"
#include "esp_random.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>
#include <strings.h>

namespace okou {
namespace {

constexpr char TAG[] = "okou_mcp";

std::string uuid_v4() {
    uint8_t b[16];
    esp_fill_random(b, sizeof(b));
    b[6] = (b[6] & 0x0F) | 0x40;
    b[8] = (b[8] & 0x3F) | 0x80;
    char out[37];
    std::snprintf(out, sizeof(out),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                  b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return out;
}

std::int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

std::string safe_str(const Json &j, const char *key) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_string())
        return {};
    return it->get<std::string>();
}

float safe_float(const Json &j, const char *key, float fallback) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number())
        return fallback;
    return it->get<float>();
}

ProviderKind classify_provider(const std::string &raw) {
    std::string s = raw;
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (s.find("claude") != std::string::npos || s.find("anthropic") != std::string::npos)
        return ProviderKind::claude;
    if (s.find("codex") != std::string::npos || s.find("openai") != std::string::npos ||
        s.find("chatgpt") != std::string::npos)
        return ProviderKind::codex;
    if (s.find("gemini") != std::string::npos || s.find("antigravity") != std::string::npos ||
        s.find("google") != std::string::npos)
        return ProviderKind::gemini;
    return ProviderKind::unknown;
}

QuotaWindow parse_window(const Json &usage, const char *key) {
    QuotaWindow w;
    if (!usage.is_object() || !usage.contains(key) || !usage[key].is_object())
        return w;
    const auto &obj = usage[key];
    w.present = true;
    w.used_percent = std::clamp(safe_float(obj, "usedPercent", 0.0f), 0.0f, 100.0f);
    if (obj.contains("remainingPercent") && obj["remainingPercent"].is_number()) {
        w.remaining_percent = std::clamp(obj["remainingPercent"].get<float>(), 0.0f, 100.0f);
    } else {
        w.remaining_percent = std::clamp(100.0f - w.used_percent, 0.0f, 100.0f);
    }
    w.reset_at_epoch = McpClient::parse_iso8601_utc(safe_str(obj, "resetAt"));
    if (obj.contains("windowSeconds") && obj["windowSeconds"].is_number_integer())
        w.window_seconds = obj["windowSeconds"].get<std::int64_t>();
    return w;
}

} // namespace

McpClient::McpClient(Config config, Http &http, Tokens tokens)
    : config_(std::move(config)), http_(http), tokens_(std::move(tokens)) {}

void McpClient::set_config(Config config) {
    config_ = std::move(config);
}

void McpClient::set_tokens(Tokens tokens) {
    tokens_ = std::move(tokens);
}

std::int64_t McpClient::parse_iso8601_utc(const std::string &iso) {
    if (iso.size() < 19 || iso.size() > 40)
        return 0;
    int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0;
    if (std::sscanf(iso.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &Y, &M, &D, &h, &m, &s) != 6)
        return 0;
    if (M < 1 || M > 12 || D < 1 || D > 31 || h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 60)
        return 0;
    std::int64_t utc =
        days_from_civil(Y, static_cast<unsigned>(M), static_cast<unsigned>(D)) * 86400LL +
        h * 3600LL + m * 60LL + s;
    const auto tz = iso.find_first_of("Z+-", 19);
    if (tz != std::string::npos && iso[tz] != 'Z') {
        int oh = 0, om = 0;
        if (std::sscanf(iso.c_str() + tz + 1, "%2d:%2d", &oh, &om) == 2 && oh <= 23 && om <= 59) {
            const std::int64_t off = oh * 3600LL + om * 60LL;
            utc -= (iso[tz] == '+' ? off : -off);
        }
    }
    return utc;
}

std::string McpClient::format_countdown(std::int64_t target_epoch, std::int64_t now_epoch) {
    if (target_epoch <= 0)
        return "--";
    if (now_epoch < 1700000000LL)
        return "SYNC";
    const std::int64_t diff = target_epoch - now_epoch;
    if (diff <= 0)
        return "NOW";
    char buf[24];
    if (diff >= 86400LL) {
        const long long days = diff / 86400LL;
        const long long hours = (diff % 86400LL) / 3600LL;
        if (days >= 10)
            std::snprintf(buf, sizeof(buf), "%lldd", days);
        else
            std::snprintf(buf, sizeof(buf), "%lldd %02lldh", days, hours);
    } else if (diff >= 3600LL) {
        const long long hours = diff / 3600LL;
        const long long mins = (diff % 3600LL) / 60LL;
        std::snprintf(buf, sizeof(buf), "%lldh %02lldm", hours, mins);
    } else {
        const long long mins = std::max<long long>(1, (diff + 59) / 60);
        std::snprintf(buf, sizeof(buf), "%lldm", mins);
    }
    return buf;
}

Json McpClient::call_tool(const std::string &name, Json arguments, long &status, Error &err) {
    err = {};
    constexpr char version[] = "2026-07-28";
    const auto id = uuid_v4();
    const Json meta = {{"io.modelcontextprotocol/protocolVersion", version},
                       {"io.modelcontextprotocol/clientCapabilities", Json::object()},
                       {"io.modelcontextprotocol/clientInfo",
                        {{"name", "okou-pulse-349"}, {"version", OKOU_APP_VERSION_STR}}}};
    const Json request = {
        {"jsonrpc", "2.0"},
        {"id", id},
        {"method", "tools/call"},
        {"params", {{"name", name}, {"arguments", std::move(arguments)}, {"_meta", meta}}}};

    const auto r = http_.request("POST", config_.api_origin + "/mcp", request.dump(),
                                 tokens_.access_token,
                                 {{"Accept", "application/json, text/event-stream"},
                                  {"Content-Type", "application/json"},
                                  {"MCP-Protocol-Version", version},
                                  {"MCP-Method", "tools/call"},
                                  {"MCP-Name", name}});
    if (!r.transport_ok()) {
        err = r.to_error();
        status = r.status;
        return nullptr;
    }
    if (r.status < 200 || r.status >= 300) {
        ESP_LOGW(TAG, "MCP HTTP status=%ld", r.status);
        status = r.status;
        return nullptr;
    }

    auto decode = [&](const Json &reply) -> Json {
        if (reply.is_discarded() || !reply.is_object() ||
            json_str(reply, "jsonrpc") != "2.0" || json_str(reply, "id") != id) {
            err.message = "Invalid MCP envelope";
            return nullptr;
        }
        const auto res_it = reply.find("result");
        if (res_it == reply.end() || !res_it->is_object()) {
            err.message = "Invalid MCP envelope";
            return nullptr;
        }
        const auto &result = *res_it;
        if (json_bool(result, "isError", false)) {
            std::string code = "MCP_ERROR";
            if (result.contains("structuredContent") && result["structuredContent"].is_object()) {
                const auto &sc = result["structuredContent"];
                if (sc.contains("error") && sc["error"].is_object()) {
                    const std::string parsed_code = safe_str(sc["error"], "code");
                    if (!parsed_code.empty())
                        code = parsed_code;
                }
            }
            if (code == "UNAUTHORIZED" || code == "FORBIDDEN") {
                status = code == "UNAUTHORIZED" ? 401 : 403;
                return nullptr;
            }
            err.message = "MCP error: " + code;
            return nullptr;
        }
        if (result.contains("structuredContent") && result["structuredContent"].is_object())
            return result["structuredContent"];
        // Fallback: parse content[0].text if structuredContent omitted
        if (result.contains("content") && result["content"].is_array() && !result["content"].empty()) {
            const auto &first = result["content"][0];
            if (first.is_object() && first.contains("text") && first["text"].is_string()) {
                auto parsed = Json::parse(first["text"].get<std::string>(), nullptr, false);
                if (!parsed.is_discarded())
                    return parsed;
                err.message = "Invalid MCP JSON content";
                return nullptr;
            }
        }
        err.message = "MCP missing structuredContent";
        return nullptr;
    };

    const auto ct = r.headers.find("content-type");
    if (ct != r.headers.end() && ct->second.rfind("text/event-stream", 0) == 0) {
        std::istringstream stream(r.body);
        std::string line, data;
        while (std::getline(stream, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() && !data.empty()) {
                auto msg = Json::parse(data, nullptr, false);
                if (!msg.is_discarded() && msg.is_object() && json_str(msg, "id") == id)
                    return decode(msg);
                data.clear();
            } else if (line.rfind("data:", 0) == 0) {
                data += line.substr(5) + "\n";
            }
        }
        err.message = "Incomplete MCP SSE stream";
        return nullptr;
    }

    return decode(r.parse_json());
}

SubscriptionResult McpClient::list_subscriptions() {
    SubscriptionResult result;
    auto data = call_tool("list_subscriptions", Json::object(), result.status, result.error);
    auto &out = result.subscriptions;
    if (!result.error.ok() || result.status != 200 || !data.is_object() ||
        !data.contains("subscriptions") || !data["subscriptions"].is_array())
        return result;

    for (const auto &item : data["subscriptions"]) {
        if (!item.is_object())
            continue;
        SubscriptionInfo s;
        s.id = safe_str(item, "id");
        s.raw_type = safe_str(item, "type");
        if (s.raw_type.empty())
            s.raw_type = safe_str(item, "provider");
        s.provider = classify_provider(s.raw_type);
        if (item.contains("isActive") && item["isActive"].is_boolean())
            s.active = item["isActive"].get<bool>();
        else if (item.contains("active") && item["active"].is_boolean())
            s.active = item["active"].get<bool>();
        s.needs_reconnect = json_bool(item, "needsReconnect", false);
        s.email = safe_str(item, "accountEmail");
        if (s.email.empty())
            s.email = safe_str(item, "email");
        s.plan = safe_str(item, "planType");
        if (s.plan.empty())
            s.plan = safe_str(item, "plan");
        if (strcasecmp(s.plan.c_str(), "free") == 0)
            continue;
        if (!s.active)
            continue;

        const Json *usage = nullptr;
        if (item.contains("subscriptionUsage") && item["subscriptionUsage"].is_object())
            usage = &item["subscriptionUsage"];
        else if (item.contains("usage") && item["usage"].is_object())
            usage = &item["usage"];

        if (usage) {
            s.five_hour = parse_window(*usage, "fiveHour");
            s.weekly = parse_window(*usage, "weekly");
        }

        // Choose soonest imminent reset across active windows, falling back to subscriptionNextResetAt
        std::int64_t soonest = 0;
        if (s.five_hour.present && s.five_hour.reset_at_epoch > 0)
            soonest = s.five_hour.reset_at_epoch;
        if (s.weekly.present && s.weekly.reset_at_epoch > 0) {
            if (soonest == 0 || s.weekly.reset_at_epoch < soonest)
                soonest = s.weekly.reset_at_epoch;
        }
        std::string next_str = safe_str(item, "subscriptionNextResetAt");
        if (next_str.empty())
            next_str = safe_str(item, "nextResetAt");
        std::int64_t next_ep = parse_iso8601_utc(next_str);
        s.next_reset_epoch = (soonest > 0) ? soonest : next_ep;

        if (item.contains("subscriptionResetCredits") && item["subscriptionResetCredits"].is_number_integer())
            s.reset_credits = item["subscriptionResetCredits"].get<int>();
        else if (item.contains("resetCredits") && item["resetCredits"].is_number_integer())
            s.reset_credits = item["resetCredits"].get<int>();

        out.push_back(std::move(s));
    }

    // Put active subscriptions first within each provider while preserving clean grouping
    std::stable_sort(out.begin(), out.end(), [](const SubscriptionInfo &a, const SubscriptionInfo &b) {
        if (a.provider != b.provider)
            return static_cast<int>(a.provider) < static_cast<int>(b.provider);
        return a.active && !b.active;
    });

    ESP_LOGI(TAG, "Fetched %u subscriptions", static_cast<unsigned>(out.size()));
    return result;
}

} // namespace okou
