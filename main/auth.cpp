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

bool set_auth_error(Error &err, const char *text, long status = 0) {
    err = {};
    err.status = status;
    err.message = text;
    return false;
}

bool read_str(const Json &j, const char *field, std::string &out, Error &err,
              bool required = false) {
    out.clear();
    if (!j.is_object())
        return set_auth_error(err, "Invalid OAuth field");
    auto i = j.find(field);
    if (i == j.end() || i->is_null()) {
        if (required)
            return set_auth_error(err, "OAuth missing required field");
        return true;
    }
    if (!i->is_string())
        return set_auth_error(err, "Invalid OAuth field");
    auto s = i->get<std::string>();
    if (s.size() > 64 * 1024 || s.find('\0') != std::string::npos)
        return set_auth_error(err, "Invalid OAuth field");
    if (required && s.empty())
        return set_auth_error(err, "OAuth missing required field");
    out = std::move(s);
    return true;
}

bool read_number(const Json &j, const char *field, std::int64_t fallback, std::int64_t &out,
                 Error &err) {
    out = fallback;
    if (!j.is_object())
        return set_auth_error(err, "Invalid OAuth numeric field");
    auto i = j.find(field);
    if (i == j.end() || i->is_null())
        return true;
    if (!i->is_number_integer())
        return set_auth_error(err, "Invalid OAuth numeric field");
    if (i->is_number_unsigned() &&
        i->get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return set_auth_error(err, "Invalid OAuth numeric field");
    out = i->get<std::int64_t>();
    return true;
}

bool secure_url(const std::string &url, Error &err) {
    if (url.rfind("https://", 0) != 0 || url.find('\0') != std::string::npos ||
        url.find('#') != std::string::npos || url.find('@') != std::string::npos)
        return set_auth_error(err, "HTTPS required");
    return true;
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
    auto j = Json::parse(body, nullptr, false);
    if (!j.is_discarded() && j.is_object()) {
        return {json_str(j, "error", "none"), json_str(j, "error_description", "")};
    }
    return {"none", ""};
}

bool post(Http &h, const std::string &url,
          const std::vector<std::pair<std::string, std::string>> &fields,
          HttpResponse &resp, Error &err) {
    if (!secure_url(url, err))
        return false;
    resp = h.request("POST", url, form(fields), {},
                     {{"Content-Type", "application/x-www-form-urlencoded"}});
    if (!resp.transport_ok()) {
        err = resp.to_error();
        return false;
    }
    return true;
}

bool checked(const HttpResponse &r, Json &out, Error &err) {
    if (!r.transport_ok()) {
        err = r.to_error();
        return false;
    }
    if (r.status < 200 || r.status >= 300) {
        auto [oauth_err, desc] = parse_oauth_error(r.body);
        err = {};
        err.status = r.status;
        err.message = oauth_err != "none" ? oauth_err : "OAuth rejected";
        err.oauth_error = std::move(oauth_err);
        err.oauth_desc = std::move(desc);
        return false;
    }
    auto j = r.parse_json();
    if (j.is_discarded() || !j.is_object())
        return set_auth_error(err, "Invalid OAuth response");
    out = std::move(j);
    return true;
}

bool parse_claims(const std::string &token, Json &out, Error &err) {
    auto a = token.find('.');
    auto b = (a == std::string::npos) ? a : token.find('.', a + 1);
    if (a == std::string::npos || b == std::string::npos ||
        token.find('.', b + 1) != std::string::npos || b == a + 1)
        return set_auth_error(err, "Org-bound JWT required");
    std::string encoded = token.substr(a + 1, b - a - 1);
    if (encoded.size() > 32768 || encoded.size() % 4 == 1)
        return set_auth_error(err, "Invalid JWT claims");
    for (char &c : encoded) {
        if (c == '-')
            c = '+';
        else if (c == '_')
            c = '/';
        else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return set_auth_error(err, "Invalid JWT claims");
    }
    while (encoded.size() % 4 != 0)
        encoded.push_back('=');

    std::string decoded(encoded.size() * 3 / 4 + 4, '\0');
    std::size_t out_len = 0;
    const int rc = mbedtls_base64_decode(
        reinterpret_cast<unsigned char *>(decoded.data()), decoded.size(), &out_len,
        reinterpret_cast<const unsigned char *>(encoded.data()), encoded.size());
    if (rc != 0)
        return set_auth_error(err, "Invalid JWT claims");
    decoded.resize(out_len);
    auto j = Json::parse(decoded, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        return set_auth_error(err, "Invalid JWT claims");
    out = std::move(j);
    return true;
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

bool OAuth::discover(Error &err) {
    err = {};
    if (!metadata_.is_null())
        return true;
    if (config_.oauth_client_id.empty())
        return set_auth_error(err, "Missing OAuth client ID");

    std::string issuer = config_.oauth_issuer;
    if (issuer.empty()) {
        std::string origin = config_.api_origin;
        while (!origin.empty() && origin.back() == '/')
            origin.pop_back();
        auto response = http_.request("GET", origin + "/.well-known/oauth-protected-resource/mcp");
        Json resource;
        if (!checked(response, resource, err))
            return false;
        auto it = resource.find("authorization_servers");
        if (it == resource.end() || !it->is_array() || it->empty() || !(*it)[0].is_string())
            return set_auth_error(err, "No OAuth issuer advertised");
        issuer = (*it)[0].get<std::string>();
        if (resource.contains("resource")) {
            std::string res_str;
            if (!read_str(resource, "resource", res_str, err, true))
                return false;
            if (res_str != config_.oauth_resource)
                return set_auth_error(err, "OAuth resource mismatch");
        }
    }

    if (!secure_url(issuer, err))
        return false;
    while (!issuer.empty() && issuer.back() == '/')
        issuer.pop_back();

    auto response = http_.request("GET", issuer + "/.well-known/openid-configuration");
    if (!response.transport_ok()) {
        err = response.to_error();
        return false;
    }
    if (response.status == 404) {
        const auto slash = issuer.find('/', issuer.find("://") + 3);
        const std::string origin = issuer.substr(0, slash);
        const std::string path = (slash == std::string::npos) ? "" : issuer.substr(slash);
        response = http_.request("GET", origin + "/.well-known/oauth-authorization-server" + path);
    }
    Json m;
    if (!checked(response, m, err))
        return false;
    std::string advertised;
    if (!read_str(m, "issuer", advertised, err, true))
        return false;
    while (!advertised.empty() && advertised.back() == '/')
        advertised.pop_back();
    if (advertised != issuer)
        return set_auth_error(err, "OAuth metadata issuer mismatch");
    std::string token_ep, device_ep;
    if (!read_str(m, "token_endpoint", token_ep, err, true) || !secure_url(token_ep, err))
        return false;
    if (!read_str(m, "device_authorization_endpoint", device_ep, err, true) ||
        !secure_url(device_ep, err))
        return false;
    if (m.contains("revocation_endpoint")) {
        std::string rev_ep;
        if (!read_str(m, "revocation_endpoint", rev_ep, err, true) || !secure_url(rev_ep, err))
            return false;
    }
    metadata_ = std::move(m);
    ESP_LOGI(TAG, "OAuth discovered issuer=%s", issuer.c_str());
    return true;
}

bool OAuth::begin(DeviceCode &out, Error &err) {
    out = {};
    if (!discover(err))
        return false;
    std::string device_ep;
    if (!read_str(metadata_, "device_authorization_endpoint", device_ep, err, true))
        return false;
    ESP_LOGI(TAG, "Starting device auth client_id=%s scope=%s",
             config_.oauth_client_id.c_str(), config_.oauth_scope.c_str());
    HttpResponse response;
    if (!post(http_, device_ep,
              {{"client_id", config_.oauth_client_id}, {"scope", config_.oauth_scope}},
              response, err))
        return false;
    Json j;
    if (!checked(response, j, err))
        return false;
    DeviceCode c;
    if (!read_str(j, "device_code", c.device_code, err, true) ||
        !read_str(j, "user_code", c.user_code, err, true) ||
        !read_str(j, "verification_uri", c.verification_uri, err, true) ||
        !secure_url(c.verification_uri, err) ||
        !read_str(j, "verification_uri_complete", c.verification_uri_complete, err, false))
        return false;
    if (!c.verification_uri_complete.empty() && !secure_url(c.verification_uri_complete, err))
        return false;
    std::int64_t interval = 5;
    std::int64_t expiry = 600;
    if (!read_number(j, "interval", 5, interval, err) ||
        !read_number(j, "expires_in", 600, expiry, err))
        return false;
    if (interval < 1 || interval > 3600 || expiry < 1 || expiry > 86400)
        return set_auth_error(err, "Invalid device timing");
    c.interval = static_cast<int>(interval);
    c.expires_in = static_cast<int>(expiry);
    c.issued_mono_s = esp_timer_get_time() / 1000000LL;
    out = std::move(c);
    return true;
}

bool OAuth::poll(const DeviceCode &code, PollResult &out, Error &err) {
    out = {};
    if (!discover(err))
        return false;
    std::string token_ep;
    if (!read_str(metadata_, "token_endpoint", token_ep, err, true))
        return false;
    HttpResponse r;
    if (!post(http_, token_ep,
              {{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
               {"device_code", code.device_code},
               {"client_id", config_.oauth_client_id}},
              r, err))
        return false;
    auto j = r.parse_json();
    if (j.is_discarded() || !j.is_object())
        return set_auth_error(err, "Invalid polling response");
    std::string e;
    if (!read_str(j, "error", e, err, false))
        return false;
    if (r.status == 400 && e == "authorization_pending") {
        out = {PollState::pending, {}};
        return true;
    }
    if (r.status == 400 && e == "slow_down") {
        out = {PollState::slow_down, {}};
        return true;
    }
    if ((r.status == 400 || r.status == 403) && e == "access_denied") {
        out = {PollState::denied, {}};
        return true;
    }
    if (r.status == 400 && e == "expired_token") {
        out = {PollState::expired, {}};
        return true;
    }
    if (!e.empty() || r.status < 200 || r.status >= 300) {
        std::string desc;
        read_str(j, "error_description", desc, err, false);
        err = {};
        err.status = r.status;
        err.message = "Token poll rejected";
        err.oauth_error = e.empty() ? "none" : e;
        err.oauth_desc = std::move(desc);
        return false;
    }
    Tokens parsed;
    if (!parse_tokens(j, parsed, err))
        return false;
    out = {PollState::authorized, std::move(parsed)};
    return true;
}

bool OAuth::parse_tokens(const Json &body, Tokens &out, Error &err, const Tokens &previous) const {
    Tokens t;
    if (!read_str(body, "access_token", t.access_token, err, true) ||
        !read_str(body, "refresh_token", t.refresh_token, err, false))
        return false;
    if (t.refresh_token.empty())
        t.refresh_token = previous.refresh_token;
    std::string type;
    if (!read_str(body, "token_type", type, err, false))
        return false;
    std::transform(type.begin(), type.end(), type.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!type.empty() && type != "bearer")
        return set_auth_error(err, "Unsupported token type");
    Json j;
    if (!parse_claims(t.access_token, j, err))
        return false;
    std::string org_id;
    if (!read_str(j, "org_id", org_id, err, false))
        return false;
    if (org_id.rfind("org_", 0) != 0 || org_id.size() <= 4)
        return set_auth_error(err, "Scan again and select a workspace");
    if (!read_str(j, "sub", t.user_id, err, true))
        return false;
    if (t.user_id.rfind("user_", 0) != 0)
        return set_auth_error(err, "Invalid user subject");
    std::string cid;
    if (!read_str(j, "client_id", cid, err, true))
        return false;
    if (cid != config_.oauth_client_id)
        return set_auth_error(err, "Access token client mismatch");
    if (!read_number(j, "exp", 0, t.expires_at, err))
        return false;
    if (t.expires_at <= 0)
        return set_auth_error(err, "Token expiry missing");
    std::int64_t seconds = -1;
    if (!read_number(body, "expires_in", -1, seconds, err))
        return false;
    if (seconds > 0 && seconds <= 365LL * 86400) {
        const auto now = static_cast<std::int64_t>(std::time(nullptr));
        if (now > 1700000000LL)
            t.expires_at = std::min(t.expires_at, now + seconds);
    }
    out = std::move(t);
    return true;
}

bool OAuth::refresh(const Tokens &previous, Tokens &out, Error &err) {
    out = {};
    auto cached = storage::read_json(token_path(config_));
    const auto binding_it = cached.find("grant_binding");
    if (json_bool(cached, "reauthorization_required", false) &&
        binding_it != cached.end() && *binding_it == grant_binding(config_))
        return set_auth_error(err, "Reauthorize device", 401);
    if (!discover(err))
        return false;
    if (previous.refresh_token.empty())
        return set_auth_error(err, "No refresh token", 401);

    std::string token_ep;
    if (!read_str(metadata_, "token_endpoint", token_ep, err, true))
        return false;
    HttpResponse response;
    if (!post(http_, token_ep,
              {{"grant_type", "refresh_token"},
               {"refresh_token", previous.refresh_token},
               {"client_id", config_.oauth_client_id}},
              response, err)) {
        // Do not lock out the session on a transient network/TLS failure.
        return false;
    }

    Json body;
    if (!checked(response, body, err) || !parse_tokens(body, out, err, previous)) {
        ESP_LOGW(TAG, "Refresh rejected (HTTP %ld: %s); writing reauthorization barrier",
                 err.status, err.message.c_str());
        storage::write_json_atomic(token_path(config_),
                                   {{"grant_binding", grant_binding(config_)},
                                    {"reauthorization_required", true}});
        if (err.status == 0)
            err.status = 401;
        return false;
    }
    return true;
}

Tokens OAuth::load() const {
    auto j = storage::read_json(token_path(config_));
    if (j.empty() || json_bool(j, "reauthorization_required", false))
        return {};
    auto binding = j.find("grant_binding");
    if (binding == j.end() || *binding != grant_binding(config_))
        return {};
    Tokens t;
    Error err;
    if (!parse_tokens(j, t, err))
        return {};
    std::int64_t persisted = t.expires_at;
    if (!read_number(j, "expires_at", t.expires_at, persisted, err))
        return {};
    if (persisted > 0)
        t.expires_at = std::min(t.expires_at, persisted);
    return t;
}

void OAuth::save(const Tokens &t) const {
    Json record = {{"access_token", t.access_token},
                   {"refresh_token", t.refresh_token},
                   {"expires_at", t.expires_at},
                   {"grant_binding", grant_binding(config_)}};
    const std::string issuer = json_str(metadata_, "issuer");
    if (!issuer.empty())
        record["resolved_oauth_issuer"] = issuer;
    storage::write_json_atomic(token_path(config_), record);
}

void OAuth::logout(const Tokens &t) {
    storage::remove_file(token_path(config_));
    Error err;
    if (!discover(err))
        return;
    const std::string rev_ep = json_str(metadata_, "revocation_endpoint");
    if (rev_ep.empty())
        return;
    const auto token = t.refresh_token.empty() ? t.access_token : t.refresh_token;
    if (!token.empty()) {
        HttpResponse resp;
        post(http_, rev_ep,
             {{"token", token},
              {"token_type_hint", t.refresh_token.empty() ? "access_token" : "refresh_token"},
              {"client_id", config_.oauth_client_id}},
             resp, err);
    }
}

} // namespace okou
