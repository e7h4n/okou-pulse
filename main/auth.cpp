// SPDX-License-Identifier: MIT
// RFC 8628 OAuth 2.0 Device Code client modeled on e7h4n/okou-zero & okou-mosaico.
#include "auth.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "storage.hpp"
#include <algorithm>
#include <cctype>
#include <ctime>
#include <limits>
#include <utility>
#include <vector>

namespace okou {
namespace {

constexpr char TAG[] = "okou_auth";

std::runtime_error auth_error(const char *text) {
    return std::runtime_error(text);
}

std::string str(const Json &j, const char *field, bool required = false) {
    auto i = j.find(field);
    if (i == j.end() || i->is_null()) {
        if (required)
            throw auth_error("OAuth missing required field");
        return {};
    }
    if (!i->is_string())
        throw auth_error("Invalid OAuth field");
    auto s = i->get<std::string>();
    if (s.size() > 64 * 1024 || s.find('\0') != std::string::npos)
        throw auth_error("Invalid OAuth field");
    if (required && s.empty())
        throw auth_error("OAuth missing required field");
    return s;
}

std::int64_t number(const Json &j, const char *field, std::int64_t fallback) {
    auto i = j.find(field);
    if (i == j.end() || i->is_null())
        return fallback;
    if (!i->is_number_integer())
        throw auth_error("Invalid OAuth numeric field");
    if (i->is_number_unsigned() &&
        i->get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw auth_error("Invalid OAuth numeric field");
    return i->get<std::int64_t>();
}

void secure_url(const std::string &url) {
    if (url.rfind("https://", 0) != 0 || url.find('\0') != std::string::npos ||
        url.find('#') != std::string::npos || url.find('@') != std::string::npos)
        throw auth_error("HTTPS required");
}

std::string form(const std::vector<std::pair<std::string, std::string>> &fields) {
    std::string out;
    for (const auto &p : fields) {
        if (p.second.empty())
            continue;
        if (!out.empty())
            out += '&';
        out += Http::encode(p.first) + "=" + Http::encode(p.second);
    }
    return out;
}

std::pair<std::string, std::string> parse_oauth_error(const std::string &body) {
    try {
        auto j = Json::parse(body);
        if (j.is_object()) {
            std::string err = j.value("error", "none");
            std::string desc = j.value("error_description", "");
            return {err, desc};
        }
    } catch (...) {
    }
    return {"none", ""};
}

HttpResponse post(Http &h, const std::string &url,
                  const std::vector<std::pair<std::string, std::string>> &fields) {
    secure_url(url);
    return h.request("POST", url, form(fields), {},
                     {{"Content-Type", "application/x-www-form-urlencoded"}});
}

Json checked(const HttpResponse &r) {
    if (r.status < 200 || r.status >= 300) {
        auto [err, desc] = parse_oauth_error(r.body);
        throw HttpError(r.status, err != "none" ? err : "OAuth rejected", false, 0, err, desc);
    }
    auto j = r.json();
    if (!j.is_object())
        throw auth_error("Invalid OAuth response");
    return j;
}

Json claims(const std::string &token) {
    auto a = token.find('.');
    auto b = (a == std::string::npos) ? a : token.find('.', a + 1);
    if (a == std::string::npos || b == std::string::npos ||
        token.find('.', b + 1) != std::string::npos || b == a + 1)
        throw auth_error("Org-bound JWT required");
    std::string encoded = token.substr(a + 1, b - a - 1);
    if (encoded.size() > 32768 || encoded.size() % 4 == 1)
        throw auth_error("Invalid JWT claims");
    for (char &c : encoded) {
        if (c == '-')
            c = '+';
        else if (c == '_')
            c = '/';
        else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            throw auth_error("Invalid JWT claims");
    }
    while (encoded.size() % 4 != 0)
        encoded.push_back('=');

    std::string decoded(encoded.size() * 3 / 4 + 4, '\0');
    std::size_t out_len = 0;
    const int rc = mbedtls_base64_decode(
        reinterpret_cast<unsigned char *>(decoded.data()), decoded.size(), &out_len,
        reinterpret_cast<const unsigned char *>(encoded.data()), encoded.size());
    if (rc != 0)
        throw auth_error("Invalid JWT claims");
    decoded.resize(out_len);
    auto j = Json::parse(decoded);
    if (!j.is_object())
        throw auth_error("Invalid JWT claims");
    return j;
}

Json grant_binding(const Config &c) {
    std::string origin = c.api_origin;
    while (!origin.empty() && origin.back() == '/')
        origin.pop_back();
    return {{"version", 2},
            {"api_origin", origin},
            {"oauth_resource", c.oauth_resource},
            {"oauth_issuer", c.oauth_issuer},
            {"client_id", c.oauth_client_id},
            {"scope", c.oauth_scope}};
}

std::string token_path(const Config &c) {
    return c.data_dir + "/tokens.json";
}

} // namespace

OAuth::OAuth(Config config, Http &http) : config_(std::move(config)), http_(http) {}

void OAuth::set_config(Config config) {
    config_ = std::move(config);
    metadata_ = nullptr;
}

void OAuth::discover() {
    if (!metadata_.is_null())
        return;
    if (config_.oauth_client_id.empty())
        throw auth_error("Missing OAuth client ID");

    std::string issuer = config_.oauth_issuer;
    if (issuer.empty()) {
        std::string origin = config_.api_origin;
        while (!origin.empty() && origin.back() == '/')
            origin.pop_back();
        auto response = http_.request("GET", origin + "/.well-known/oauth-protected-resource/mcp");
        auto resource = checked(response);
        auto it = resource.find("authorization_servers");
        if (it == resource.end() || !it->is_array() || it->empty() || !(*it)[0].is_string())
            throw auth_error("No OAuth issuer advertised");
        issuer = (*it)[0].get<std::string>();
        if (resource.contains("resource") &&
            str(resource, "resource", true) != config_.oauth_resource)
            throw auth_error("OAuth resource mismatch");
    }

    secure_url(issuer);
    while (!issuer.empty() && issuer.back() == '/')
        issuer.pop_back();

    auto response = http_.request("GET", issuer + "/.well-known/openid-configuration");
    if (response.status == 404) {
        const auto slash = issuer.find('/', issuer.find("://") + 3);
        const std::string origin = issuer.substr(0, slash);
        const std::string path = (slash == std::string::npos) ? "" : issuer.substr(slash);
        response = http_.request("GET", origin + "/.well-known/oauth-authorization-server" + path);
    }
    auto m = checked(response);
    auto advertised = str(m, "issuer", true);
    while (!advertised.empty() && advertised.back() == '/')
        advertised.pop_back();
    if (advertised != issuer)
        throw auth_error("OAuth metadata issuer mismatch");
    secure_url(str(m, "token_endpoint", true));
    secure_url(str(m, "device_authorization_endpoint", true));
    if (m.contains("revocation_endpoint"))
        secure_url(str(m, "revocation_endpoint", true));
    metadata_ = std::move(m);
    ESP_LOGI(TAG, "OAuth discovered issuer=%s", issuer.c_str());
}

DeviceCode OAuth::begin() {
    discover();
    ESP_LOGI(TAG, "Starting device auth client_id=%s scope=%s",
             config_.oauth_client_id.c_str(), config_.oauth_scope.c_str());
    auto response = post(http_, str(metadata_, "device_authorization_endpoint", true),
                         {{"client_id", config_.oauth_client_id},
                          {"scope", config_.oauth_scope}});
    auto j = checked(response);
    DeviceCode c;
    c.device_code = str(j, "device_code", true);
    c.user_code = str(j, "user_code", true);
    c.verification_uri = str(j, "verification_uri", true);
    secure_url(c.verification_uri);
    c.verification_uri_complete = str(j, "verification_uri_complete");
    if (!c.verification_uri_complete.empty())
        secure_url(c.verification_uri_complete);
    auto interval = number(j, "interval", 5);
    auto expiry = number(j, "expires_in", 600);
    if (interval < 1 || interval > 3600 || expiry < 1 || expiry > 86400)
        throw auth_error("Invalid device timing");
    c.interval = static_cast<int>(interval);
    c.expires_in = static_cast<int>(expiry);
    c.issued_mono_s = esp_timer_get_time() / 1000000LL;
    return c;
}

PollResult OAuth::poll(const DeviceCode &code) {
    discover();
    auto r = post(http_, str(metadata_, "token_endpoint", true),
                  {{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
                   {"device_code", code.device_code},
                   {"client_id", config_.oauth_client_id}});
    auto j = r.json();
    if (!j.is_object())
        throw auth_error("Invalid polling response");
    auto e = str(j, "error");
    if (r.status == 400 && e == "authorization_pending")
        return {PollState::pending, {}};
    if (r.status == 400 && e == "slow_down")
        return {PollState::slow_down, {}};
    if ((r.status == 400 || r.status == 403) && e == "access_denied")
        return {PollState::denied, {}};
    if (r.status == 400 && e == "expired_token")
        return {PollState::expired, {}};
    if (!e.empty() || r.status < 200 || r.status >= 300)
        throw HttpError(r.status, "Token poll rejected", false, 0, e, str(j, "error_description"));
    return {PollState::authorized, parse_tokens(j)};
}

Tokens OAuth::parse_tokens(const Json &body, const Tokens &previous) const {
    Tokens t;
    t.access_token = str(body, "access_token", true);
    t.refresh_token = str(body, "refresh_token");
    if (t.refresh_token.empty())
        t.refresh_token = previous.refresh_token;
    auto type = str(body, "token_type");
    std::transform(type.begin(), type.end(), type.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!type.empty() && type != "bearer")
        throw auth_error("Unsupported token type");
    auto j = claims(t.access_token);
    const auto org_id = str(j, "org_id");
    if (org_id.rfind("org_", 0) != 0 || org_id.size() <= 4)
        throw auth_error("Scan again and select a workspace");
    t.user_id = str(j, "sub", true);
    if (t.user_id.rfind("user_", 0) != 0)
        throw auth_error("Invalid user subject");
    if (str(j, "client_id", true) != config_.oauth_client_id)
        throw auth_error("Access token client mismatch");
    t.expires_at = number(j, "exp", 0);
    if (t.expires_at <= 0)
        throw auth_error("Token expiry missing");
    auto seconds = number(body, "expires_in", -1);
    if (seconds > 0 && seconds <= 365LL * 86400) {
        const auto now = static_cast<std::int64_t>(std::time(nullptr));
        if (now > 1700000000LL)
            t.expires_at = std::min(t.expires_at, now + seconds);
    }
    return t;
}

Tokens OAuth::refresh(const Tokens &previous) {
    auto cached = storage::read_json(token_path(config_));
    if (cached.value("reauthorization_required", false) &&
        cached.value("grant_binding", Json::object()) == grant_binding(config_))
        throw HttpError(401, "Reauthorize device");
    discover();
    if (previous.refresh_token.empty())
        throw HttpError(401, "No refresh token");
    try {
        auto response = post(http_, str(metadata_, "token_endpoint", true),
                             {{"grant_type", "refresh_token"},
                              {"refresh_token", previous.refresh_token},
                              {"client_id", config_.oauth_client_id}});
        auto body = checked(response);
        return parse_tokens(body, previous);
    } catch (...) {
        ESP_LOGW(TAG, "Refresh failed; writing reauthorization barrier");
        storage::write_json_atomic(token_path(config_),
                                   {{"grant_binding", grant_binding(config_)},
                                    {"reauthorization_required", true}});
        throw HttpError(401, "Refresh failed");
    }
}

Tokens OAuth::load() const {
    auto j = storage::read_json(token_path(config_));
    if (j.empty() || j.value("reauthorization_required", false))
        return {};
    auto binding = j.find("grant_binding");
    if (binding == j.end() || *binding != grant_binding(config_))
        return {};
    try {
        auto t = parse_tokens(j);
        auto persisted = number(j, "expires_at", t.expires_at);
        if (persisted > 0)
            t.expires_at = std::min(t.expires_at, persisted);
        return t;
    } catch (...) {
        return {};
    }
}

void OAuth::save(const Tokens &t) const {
    Json record = {{"access_token", t.access_token},
                   {"refresh_token", t.refresh_token},
                   {"expires_at", t.expires_at},
                   {"grant_binding", grant_binding(config_)}};
    if (!metadata_.is_null())
        record["resolved_oauth_issuer"] = str(metadata_, "issuer", true);
    storage::write_json_atomic(token_path(config_), record);
}

void OAuth::logout(const Tokens &t) {
    storage::remove_file(token_path(config_));
    try {
        discover();
        if (!metadata_.contains("revocation_endpoint"))
            return;
        const auto token = t.refresh_token.empty() ? t.access_token : t.refresh_token;
        if (!token.empty()) {
            post(http_, str(metadata_, "revocation_endpoint", true),
                 {{"token", token},
                  {"token_type_hint", t.refresh_token.empty() ? "access_token" : "refresh_token"},
                  {"client_id", config_.oauth_client_id}});
        }
    } catch (...) {
    }
}

} // namespace okou
