// SPDX-License-Identifier: MIT
#include "web_server.hpp"
#include "web_page.hpp"
#include "web_access.hpp"
#include "eh_agent.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include <mutex>
#include "lwip/sockets.h"

namespace okou::web {
namespace {
std::mutex mutex;
std::vector<SubscriptionInfo> subscriptions;
EspHubStats stats;
SystemStatus system_status;
std::time_t updated = 0;
bool sync_ok = false;
httpd_handle_t server = nullptr;
esp_err_t root(httpd_req_t *req) {
    std::string html;
    {
        std::lock_guard<std::mutex> lock(mutex);
        html = page(subscriptions, stats, system_status, std::time(nullptr), updated, sync_ok);
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    return httpd_resp_send(req, html.data(), html.size());
}
}
void update_system(const SystemStatus &s) {
    std::lock_guard<std::mutex> lock(mutex);
    system_status = s;
}
void update_data(const std::vector<SubscriptionInfo> &subs, const EspHubStats &hub, bool ok) {
    std::lock_guard<std::mutex> lock(mutex);
    stats = hub;
    sync_ok = ok;
    if (ok) {
        subscriptions = subs;
        updated = std::time(nullptr);
    }
}
void clear_subscriptions() {
    std::lock_guard<std::mutex> lock(mutex);
    subscriptions.clear();
    updated = 0;
    sync_ok = false;
}
void sync_failed() {
    std::lock_guard<std::mutex> lock(mutex);
    sync_ok = false;
}
void start() {
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.stack_size = 8192;
    cfg.max_open_sockets = 3;
    cfg.lru_purge_enable = true;
    // Only EspHub's owner-authenticated tunnel may reach subscription data.
    cfg.open_fn = [](httpd_handle_t, int fd) -> esp_err_t {
        sockaddr_storage peer{};
        socklen_t len = sizeof(peer);
        if (getpeername(fd, reinterpret_cast<sockaddr *>(&peer), &len) != 0)
            return ESP_FAIL;
        if (peer.ss_family == AF_INET) {
            const auto *v4 = reinterpret_cast<const sockaddr_in *>(&peer);
            return ntohl(v4->sin_addr.s_addr) == INADDR_LOOPBACK ? ESP_OK : ESP_FAIL;
        }
#if CONFIG_LWIP_IPV6
        if (peer.ss_family == AF_INET6) {
            const auto *v6 = reinterpret_cast<const sockaddr_in6 *>(&peer);
            return ipv6_loopback(v6->sin6_addr.s6_addr) ? ESP_OK : ESP_FAIL;
        }
#endif
        return ESP_FAIL;
    };
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) { ESP_LOGE("pulse_web", "HTTP start failed: %s", esp_err_to_name(err)); return; }
    httpd_uri_t uri{};
    uri.uri = "/";
    uri.method = HTTP_GET;
    uri.handler = root;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &uri));
    eh_tunnel_config_t tunnel = EH_TUNNEL_CONFIG_DEFAULT();
    tunnel.max_streams = 2;
    err = eh_tunnel_enable(&tunnel);
    if (err != ESP_OK) { ESP_LOGE("pulse_web", "Tunnel enable failed: %s", esp_err_to_name(err)); return; }
    ESP_LOGI("pulse_web", "Snapshot webserver ready on port 80 (owner-only tunnel, no auto-refresh)");
}
} // namespace okou::web
