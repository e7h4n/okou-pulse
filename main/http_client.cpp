// SPDX-License-Identifier: MIT
#include "http_client.hpp"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <algorithm>
#include <cctype>
#include <cerrno>

namespace okou {
namespace {

constexpr char TAG[] = "okou_http";

struct HeaderCollector {
    std::map<std::string, std::string> *headers = nullptr;
};

esp_err_t on_http_event(esp_http_client_event_t *evt) {
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->user_data && evt->header_key &&
        evt->header_value) {
        auto *collector = static_cast<HeaderCollector *>(evt->user_data);
        std::string key(evt->header_key);
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        (*collector->headers)[key] = std::string(evt->header_value);
    }
    return ESP_OK;
}

esp_http_client_method_t parse_method(const std::string &method) {
    if (method == "POST")
        return HTTP_METHOD_POST;
    if (method == "PUT")
        return HTTP_METHOD_PUT;
    if (method == "DELETE")
        return HTTP_METHOD_DELETE;
    if (method == "PATCH")
        return HTTP_METHOD_PATCH;
    return HTTP_METHOD_GET;
}

} // namespace

Http::Http(std::atomic_bool *cancelled) : cancelled_(cancelled) {}

std::string Http::encode(const std::string &value) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3 / 2 + 8);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

HttpResponse Http::request(const std::string &method, const std::string &url,
                           std::string_view body, const std::string &bearer,
                           const std::map<std::string, std::string> &headers,
                           std::size_t body_limit) {
    auto fail = [](long status, std::string msg, bool uncertain, int err) {
        HttpResponse r;
        r.status = status;
        r.uncertain = uncertain;
        r.transport_err = err != 0 ? err : ESP_FAIL;
        r.error = std::move(msg);
        return r;
    };

    if (cancelled_ && cancelled_->load())
        return fail(0, "Request cancelled", false, ESP_ERR_TIMEOUT);
    if (url.rfind("https://", 0) != 0)
        return fail(0, "HTTPS required", false, ESP_ERR_INVALID_ARG);

    HttpResponse resp;
    HeaderCollector collector{&resp.headers};

    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = parse_method(method);
    cfg.timeout_ms = 25000;
    cfg.buffer_size = 4096;
    cfg.buffer_size_tx = 2048;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = on_http_event;
    cfg.user_data = &collector;
    cfg.user_agent = "okou-pulse-349/" OKOU_APP_VERSION_STR;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client)
        return fail(0, "HTTP client init failed", false, ESP_ERR_NO_MEM);

    struct Guard {
        esp_http_client_handle_t h;
        ~Guard() {
            esp_http_client_close(h);
            esp_http_client_cleanup(h);
        }
    } guard{client};

    if (!bearer.empty()) {
        std::string auth = "Bearer " + bearer;
        esp_http_client_set_header(client, "Authorization", auth.c_str());
    }
    for (const auto &kv : headers) {
        esp_http_client_set_header(client, kv.first.c_str(), kv.second.c_str());
    }

    const int write_len = static_cast<int>(body.size());
    esp_err_t err = esp_http_client_open(client, write_len);
    // Retrying esp_http_client_open() on ESP_ERR_HTTP_CONNECT is safe for all methods
    // because the TCP/TLS handshake failed before any request bytes were sent.
    int retries = 0;
    while (err == ESP_ERR_HTTP_CONNECT && retries < 2 && !(cancelled_ && cancelled_->load())) {
        ++retries;
        ESP_LOGW(TAG, "Retrying %s HTTPS connection (%d/2) in 2s", method.c_str(), retries);
        esp_http_client_close(client);
        vTaskDelay(pdMS_TO_TICKS(2000));
        err = esp_http_client_open(client, write_len);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HTTP open failed: %s", esp_err_to_name(err));
        return fail(0, "Network unavailable", false, static_cast<int>(err));
    }

    std::size_t written = 0;
    while (written < body.size()) {
        if (cancelled_ && cancelled_->load())
            return fail(0, "Request cancelled", written > 0, ESP_ERR_TIMEOUT);
        const std::size_t chunk = std::min<std::size_t>(4096U, body.size() - written);
        const int n = esp_http_client_write(client, body.data() + written, static_cast<int>(chunk));
        if (n < 0)
            return fail(0, "Write failed", written > 0, ESP_FAIL);
        written += static_cast<std::size_t>(n);
    }

    const int64_t content_len = esp_http_client_fetch_headers(client);
    if (content_len < 0)
        return fail(0, "Response timeout", written > 0, ESP_FAIL);
    if (content_len > 0 && static_cast<std::size_t>(content_len) > body_limit)
        return fail(0, "Response too large", false, ESP_ERR_NO_MEM);
    if (content_len > 0)
        resp.body.reserve(static_cast<std::size_t>(content_len));

    resp.status = esp_http_client_get_status_code(client);

    char buf[2048];
    for (;;) {
        if (cancelled_ && cancelled_->load())
            return fail(resp.status, "Request cancelled", true, ESP_ERR_TIMEOUT);
        const int n = esp_http_client_read(client, buf, sizeof(buf));
        if (n < 0)
            return fail(resp.status, "Read interrupted", true, ESP_FAIL);
        if (n == 0) {
            if (esp_http_client_is_complete_data_received(client))
                break;
            if (esp_http_client_get_errno(client) == EAGAIN)
                continue;
            break;
        }
        if (resp.body.size() + static_cast<std::size_t>(n) > body_limit)
            return fail(resp.status, "Response too large", false, ESP_ERR_NO_MEM);
        resp.body.append(buf, static_cast<std::size_t>(n));
    }

    return resp;
}

} // namespace okou
