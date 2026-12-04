// SPDX-License-Identifier: MIT
// Okou Pulse for Waveshare ESP32-S3-Touch-LCD-3.49B
//   - EspHub SDK v9.1.0 managed Wi-Fi + remote logs + OTA + remote commands
//   - RFC 8628 Device Code OAuth (okou-zero flow) persisted in /data LittleFS
//   - Okou MCP `list_subscriptions` live quota polling (every 60s + on-demand)
//   - 640x172 Matrix digital rain + concentric 5h/7d rings + official brand logos
#include "auth.hpp"
#include "display_bsp.hpp"
#include "eh_agent.h"
#include "eh_agent_ext.h"
#include "esp_netif_sntp.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_client.hpp"
#include "mcp_client.hpp"
#include "okou_types.hpp"
#include "storage.hpp"
#include "ui.hpp"
#include "web_server.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>

extern "C" const lv_img_dsc_t usb_power_hint;

namespace {

constexpr char TAG[] = "okou_pulse";
constexpr int POLL_INTERVAL_SEC = 60;

std::mutex g_state_mtx;
okou::Config g_cfg;
std::atomic_bool g_want_refresh{false};
std::atomic_bool g_want_reauth{false};
std::atomic_bool g_want_config_reload{false};
std::unique_ptr<okou::PulseUI> g_ui;

void register_esphub_commands() {
    eh_cmd_register("refresh", "Fetch subscriptions immediately",
                    [](int, char **, eh_out_t *out) -> int {
                        g_want_refresh.store(true);
                        eh_outf(out, "Refresh queued\n");
                        return 0;
                    });

    eh_cmd_register("reauth", "Sign out and start fresh Device Code login",
                    [](int, char **, eh_out_t *out) -> int {
                        g_want_reauth.store(true);
                        eh_outf(out, "Reauth queued\n");
                        return 0;
                    });

    eh_cmd_register("mode", "Toggle dual (5h/7d) vs single ring mode",
                    [](int, char **, eh_out_t *out) -> int {
                        bool dual = true;
                        {
                            std::lock_guard<std::mutex> lk(g_state_mtx);
                            g_cfg.dual_ring = !g_cfg.dual_ring;
                            dual = g_cfg.dual_ring;
                            okou::storage::save_config_overrides(g_cfg);
                        }
                        if (okou::bsp::lvgl_lock(200)) {
                            if (g_ui) g_ui->set_dual_ring(dual);
                            okou::bsp::lvgl_unlock();
                        }
                        eh_outf(out, "Ring mode: %s\n", dual ? "dual (5h/7d)" : "single");
                        return 0;
                    });

    eh_cmd_register("flip", "Flip display and touch 180 degrees",
                    [](int, char **, eh_out_t *out) -> int {
                        bool flipped = false;
                        {
                            std::lock_guard<std::mutex> lk(g_state_mtx);
                            g_cfg.flip_180 = !g_cfg.flip_180;
                            flipped = g_cfg.flip_180;
                            okou::storage::save_config_overrides(g_cfg);
                        }
                        okou::bsp::set_flip_180(flipped);
                        eh_outf(out, "Flip 180: %s\n", flipped ? "on" : "off");
                        return 0;
                    });

    eh_cmd_register("set_client", "Set OAuth client_id [scope] and restart Device Code flow",
                    [](int argc, char **argv, eh_out_t *out) -> int {
                        if (argc < 2 || !argv[1][0] || (argc >= 3 && std::string(argv[2]) != okou::Config{}.oauth_scope)) {
                            eh_outf(out, "Usage: set_client <client_id> [scope]\n");
                            return 1;
                        }
                        {
                            std::lock_guard<std::mutex> lk(g_state_mtx);
                            g_cfg.oauth_client_id = argv[1];
                            okou::storage::save_config_overrides(g_cfg);
                        }
                        g_want_config_reload.store(true);
                        g_want_reauth.store(true);
                        eh_outf(out, "Updated client_id=%s\n", argv[1]);
                        return 0;
                    });

    eh_cmd_register("set_esphub_stats", "Set EspHub stats endpoint: set_esphub_stats <url> [cf_client_id] [cf_client_secret]",
                    [](int argc, char **argv, eh_out_t *out) -> int {
                        if (argc < 2 || std::strncmp(argv[1], "https://", 8) != 0) {
                            eh_outf(out, "Usage: set_esphub_stats <https://...> [cf_client_id] [cf_client_secret]\n");
                            return 1;
                        }
                        {
                            std::lock_guard<std::mutex> lk(g_state_mtx);
                            g_cfg.esphub_stats_url = argv[1];
                            g_cfg.esphub_cf_client_id = (argc >= 3 && argv[2]) ? argv[2] : "";
                            g_cfg.esphub_cf_client_secret = (argc >= 4 && argv[3]) ? argv[3] : "";
                            okou::storage::save_config_overrides(g_cfg);
                        }
                        g_want_config_reload.store(true);
                        g_want_refresh.store(true);
                        eh_outf(out, "Saved EspHub stats URL (credentials stored locally)\n");
                        return 0;
                    });

    eh_cmd_register("clear_esphub_stats", "Clear EspHub online stats configuration",
                    [](int, char **, eh_out_t *out) -> int {
                        {
                            std::lock_guard<std::mutex> lk(g_state_mtx);
                            g_cfg.esphub_stats_url.clear();
                            g_cfg.esphub_cf_client_id.clear();
                            g_cfg.esphub_cf_client_secret.clear();
                            okou::storage::save_config_overrides(g_cfg);
                        }
                        g_want_config_reload.store(true);
                        g_want_refresh.store(true);
                        eh_outf(out, "Cleared EspHub stats config\n");
                        return 0;
                    });

    eh_cmd_register("bootloader", "Enter EspHub Bootloader for OTA",
                    [](int, char **, eh_out_t *out) -> int {
                        eh_outf(out, "Entering EspHub bootloader...\n");
                        vTaskDelay(pdMS_TO_TICKS(150));
                        eh_enter_bootloader();
                        return 0;
                    });
}

bool show_power_off() {
    // Keep the shutdown notice above any updates from the network worker.
    okou::bsp::lvgl_lock(-1);
    auto *panel = lv_obj_create(lv_layer_top());
    lv_obj_set_size(panel, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(panel, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    auto *label = lv_label_create(panel);
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_label_set_text(label, "POWERING OFF...");
    lv_obj_center(label);
    lv_refr_now(nullptr);
    okou::bsp::lvgl_unlock();
    vTaskDelay(pdMS_TO_TICKS(350));

    const bool released = okou::bsp::release_power_latch();
    okou::bsp::lvgl_lock(-1);
    if (released) {
        lv_label_set_text(label, "RELEASE PWR");
        lv_obj_align(label, LV_ALIGN_CENTER, 0, -18);
        auto *hint = lv_img_create(panel);
        lv_img_set_src(hint, &usb_power_hint);
        lv_obj_set_style_img_recolor(hint, lv_color_white(), 0);
        lv_obj_align(hint, LV_ALIGN_CENTER, 0, 17);
    } else {
        ESP_LOGE(TAG, "SYS_EN release failed");
        lv_label_set_text(label, "POWER OFF FAILED - RELEASE AND RETRY");
        lv_obj_center(label);
    }
    okou::bsp::lvgl_unlock();
    if (!released) {
        vTaskDelay(pdMS_TO_TICKS(1500));
        okou::bsp::lvgl_lock(-1);
        lv_obj_del(panel);
        okou::bsp::lvgl_unlock();
    }
    return released;
}

void status_and_button_task(void *) {
    bool armed = false;
    bool power_off_requested = false;
    int64_t released_since = 0;
    int64_t pressed_since = 0;
    ESP_LOGI(TAG, "PWR monitor started: GPIO16 active-low, release to arm, hold 3000 ms");
    int press_ticks = 0;
    int sec_acc = 0;
    for (;;) {
        const int64_t now_us = esp_timer_get_time();
        if (!okou::bsp::power_button_pressed()) {
            pressed_since = 0;
            if (!released_since) released_since = now_us;
            if (now_us - released_since >= 100000) armed = true;
        } else {
            released_since = 0;
            if (armed && !power_off_requested) {
                if (!pressed_since) pressed_since = now_us;
                if (now_us - pressed_since >= 3000000) {
                    armed = false;
                    power_off_requested = show_power_off();
                }
            }
        }
        // Poll BOOT button (GPIO0) every 100ms
        if (okou::bsp::boot_button_pressed()) {
            press_ticks++;
            if (press_ticks == 30) { // 3s hold -> Re-authenticate
                ESP_LOGI(TAG, "BOOT held 3s: triggering reauth");
                g_want_reauth.store(true);
            } else if (press_ticks == 60) { // 6s hold -> EspHub Bootloader
                ESP_LOGI(TAG, "BOOT held 6s: entering bootloader");
                eh_enter_bootloader();
            }
        } else {
            if (press_ticks >= 1 && press_ticks < 20) { // Short press -> Toggle Dual/Single Ring
                bool dual = true;
                {
                    std::lock_guard<std::mutex> lk(g_state_mtx);
                    g_cfg.dual_ring = !g_cfg.dual_ring;
                    dual = g_cfg.dual_ring;
                    okou::storage::save_config_overrides(g_cfg);
                }
                if (okou::bsp::lvgl_lock(200)) {
                    if (g_ui) g_ui->set_dual_ring(dual);
                    okou::bsp::lvgl_unlock();
                }
            }
            press_ticks = 0;
        }

        // Poll EspHub JSON messages (devices_send)
        if (char *msg = eh_message_receive()) {
            auto j = okou::Json::parse(msg, nullptr, false);
            if (!j.is_discarded() && j.is_object()) {
                const auto &payload = j.contains("payload") && j["payload"].is_object()
                                          ? j["payload"]
                                          : j;
                const std::string cmd = okou::json_str(payload, "cmd");
                if (cmd == "power_status") {
                    ESP_LOGI(TAG, "PWR monitor GPIO16 active-low armed=%d off_requested=%d uptime_s=%lld",
                             armed, power_off_requested, static_cast<long long>(now_us / 1000000));
                } else if (cmd == "refresh") g_want_refresh.store(true);
                else if (cmd == "reauth") g_want_reauth.store(true);
                else if (cmd == "bootloader") eh_enter_bootloader();
                else if (cmd == "flip") {
                    bool flipped = false;
                    {
                        std::lock_guard<std::mutex> lk(g_state_mtx);
                        g_cfg.flip_180 = !g_cfg.flip_180;
                        flipped = g_cfg.flip_180;
                        okou::storage::save_config_overrides(g_cfg);
                    }
                    okou::bsp::set_flip_180(flipped);
                } else if (cmd == "set_config") {
                    std::lock_guard<std::mutex> lk(g_state_mtx);
                    if (payload.contains("client_id") && payload["client_id"].is_string())
                        g_cfg.oauth_client_id = payload["client_id"].get<std::string>();
                    okou::storage::save_config_overrides(g_cfg);
                    g_want_config_reload.store(true);
                    g_want_reauth.store(true);
                } else if (cmd == "set_esphub_stats") {
                    const std::string url = okou::json_str(payload, "url");
                    if (url.rfind("https://", 0) == 0) {
                        {
                            std::lock_guard<std::mutex> lk(g_state_mtx);
                            g_cfg.esphub_stats_url = url;
                            g_cfg.esphub_cf_client_id = okou::json_str(payload, "client_id");
                            g_cfg.esphub_cf_client_secret = okou::json_str(payload, "client_secret");
                            okou::storage::save_config_overrides(g_cfg);
                        }
                        g_want_config_reload.store(true);
                        g_want_refresh.store(true);
                        ESP_LOGI(TAG, "Configured EspHub stats endpoint via message");
                    } else {
                        ESP_LOGW(TAG, "Ignored set_esphub_stats with invalid URL");
                    }
                } else if (cmd == "clear_esphub_stats") {
                    {
                        std::lock_guard<std::mutex> lk(g_state_mtx);
                        g_cfg.esphub_stats_url.clear();
                        g_cfg.esphub_cf_client_id.clear();
                        g_cfg.esphub_cf_client_secret.clear();
                        okou::storage::save_config_overrides(g_cfg);
                    }
                    g_want_config_reload.store(true);
                    g_want_refresh.store(true);
                    ESP_LOGI(TAG, "Cleared EspHub stats config");
                }
            }
            std::free(msg);
        }

        if (!power_off_requested) okou::bsp::poll_orientation();

        // Every 1s update status bar (Wi-Fi, battery, clock, reset countdowns)
        if (++sec_acc >= 10) {
            sec_acc = 0;
            const auto st = okou::bsp::poll_system_status();
            okou::web::update_system(st);
            if (okou::bsp::lvgl_lock(100)) {
                if (g_ui) {
                    g_ui->update_system(st);
                    g_ui->refresh_countdowns();
                }
                okou::bsp::lvgl_unlock();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

okou::EspHubStats fetch_esphub_stats(okou::Http &http, const okou::Config &cfg,
                                     const okou::EspHubStats &prev) {
    okou::EspHubStats st = prev;
    st.configured = !cfg.esphub_stats_url.empty();
    if (!st.configured) {
        st.loaded = false;
        st.error = false;
        st.online_count = 0;
        st.total_things = 0;
        return st;
    }

    std::map<std::string, std::string> headers = {{"Accept", "application/json"}};
    if (!cfg.esphub_cf_client_id.empty())
        headers["CF-Access-Client-Id"] = cfg.esphub_cf_client_id;
    if (!cfg.esphub_cf_client_secret.empty())
        headers["CF-Access-Client-Secret"] = cfg.esphub_cf_client_secret;

    const auto r = http.request("GET", cfg.esphub_stats_url, {}, {}, headers, 8192);
    if (!r.transport_ok()) {
        ESP_LOGW(TAG, "EspHub stats fetch error: %s", r.error.c_str());
    } else if (r.status == 200) {
        auto j = r.parse_json();
        if (!j.is_discarded() && j.is_object() && j.contains("onlineCount") &&
            j["onlineCount"].is_number_integer()) {
            st.online_count = j["onlineCount"].get<int>();
            st.total_things = okou::json_int(j, "totalThings", st.online_count);
            st.loaded = true;
            st.error = false;
            ESP_LOGI(TAG, "EspHub online stats: %d / %d", st.online_count, st.total_things);
            return st;
        }
        ESP_LOGW(TAG, "EspHub stats JSON missing onlineCount");
    } else {
        ESP_LOGW(TAG, "EspHub stats HTTP status=%ld", r.status);
    }

    st.error = true;
    return st;
}

void okou_worker_task(void *) {
    okou::Http http;
    okou::Config local_cfg;
    {
        std::lock_guard<std::mutex> lk(g_state_mtx);
        local_cfg = g_cfg;
    }

    okou::OAuth oauth(local_cfg, http);
    okou::Tokens tokens = oauth.load();
    okou::McpClient mcp(local_cfg, http, tokens);
    okou::EspHubStats esphub_stats;
    esphub_stats.configured = !local_cfg.esphub_stats_url.empty();

    // Wait for Wi-Fi connection (managed by eh_manage_wifi)
    while (!eh_net_has_ip()) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    esp_sntp_config_t clock_config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_sntp_init(&clock_config));
    ESP_LOGI(TAG, "Wi-Fi online; entering Okou auth & MCP loop");

    int64_t next_fetch_mono_s = 0;
    bool has_loaded_once = false;
    int consecutive_sync_errors = 0;

    for (;;) {
        if (g_want_config_reload.exchange(false)) {
            std::lock_guard<std::mutex> lk(g_state_mtx);
            local_cfg = g_cfg;
            oauth.set_config(local_cfg);
            mcp.set_config(local_cfg);
            const bool now_cfg = !local_cfg.esphub_stats_url.empty();
            if (esphub_stats.configured != now_cfg) {
                esphub_stats = {};
                esphub_stats.configured = now_cfg;
                if (okou::bsp::lvgl_lock(200)) {
                    if (g_ui) g_ui->update_esphub_stats(esphub_stats);
                    okou::bsp::lvgl_unlock();
                }
            }
        }

        if (g_want_reauth.exchange(false)) {
            ESP_LOGI(TAG, "Clearing stored tokens for fresh Device Code sign-in");
            okou::web::clear_subscriptions();
            oauth.logout(tokens);
            tokens = {};
            mcp.set_tokens(tokens);
            has_loaded_once = false;
            consecutive_sync_errors = 0;
            next_fetch_mono_s = 0;
        }

        // Wait if Wi-Fi drops
        if (!eh_net_has_ip()) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        // Phase 1: Ensure we have valid OAuth tokens (RFC 8628 Device Code flow)
        if (!tokens.valid()) {
            auto show_auth_error = [](const okou::Error &e) {
                ESP_LOGE(TAG, "Device auth error (HTTP %ld, %s): %s (%s)", e.status,
                         e.oauth_error.c_str(), e.message.c_str(), e.oauth_desc.c_str());
                std::string detail =
                    !e.oauth_desc.empty()
                        ? e.oauth_desc
                        : (e.status > 0
                               ? (std::string("HTTP ") + std::to_string(e.status) + " · " + e.message)
                               : e.message);
                if (okou::bsp::lvgl_lock(200)) {
                    g_ui->show_error(e.oauth_error != "none" ? ("OAUTH: " + e.oauth_error)
                                                             : "AUTH ERROR",
                                     detail);
                    okou::bsp::lvgl_unlock();
                }
                const int wait_s = e.status > 0 ? 15 : 10;
                for (int i = 0; i < wait_s && !g_want_reauth.load() && !g_want_config_reload.load(); ++i)
                    vTaskDelay(pdMS_TO_TICKS(1000));
            };

            if (okou::bsp::lvgl_lock(200)) {
                g_ui->show_booting("REQUESTING DEVICE CODE...");
                okou::bsp::lvgl_unlock();
            }

            okou::DeviceCode code;
            okou::Error auth_err;
            if (!oauth.begin(code, auth_err)) {
                show_auth_error(auth_err);
                continue;
            }
            ESP_LOGI(TAG, "Device Code ready");

            int poll_interval = std::max(3, code.interval);
            const int64_t deadline_s = code.issued_mono_s + code.expires_in;

            while (!g_want_reauth.load() && !g_want_config_reload.load()) {
                const int64_t now_s = esp_timer_get_time() / 1000000LL;
                const int rem = static_cast<int>(deadline_s - now_s);
                if (rem <= 0) {
                    ESP_LOGW(TAG, "Device code expired; requesting new code");
                    break;
                }

                if (okou::bsp::lvgl_lock(200)) {
                    g_ui->show_login(code, rem);
                    okou::bsp::lvgl_unlock();
                }

                // Sleep in 1s chunks so countdown ticks smoothly and UI buttons react fast
                for (int s = 0; s < poll_interval; ++s) {
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    if (g_want_reauth.load() || g_want_config_reload.load())
                        break;
                    const int r2 = static_cast<int>(deadline_s - (esp_timer_get_time() / 1000000LL));
                    if (r2 > 0 && okou::bsp::lvgl_lock(100)) {
                        g_ui->show_login(code, r2);
                        okou::bsp::lvgl_unlock();
                    }
                }
                if (g_want_reauth.load() || g_want_config_reload.load())
                    break;

                okou::PollResult res;
                if (!oauth.poll(code, res, auth_err)) {
                    if (auth_err.is_transport()) {
                        ESP_LOGW(TAG, "Device poll transient network error: %s",
                                 auth_err.message.c_str());
                        continue;
                    }
                    show_auth_error(auth_err);
                    break;
                }
                if (res.state == okou::PollState::authorized) {
                    tokens = res.tokens;
                    oauth.save(tokens);
                    mcp.set_tokens(tokens);
                    ESP_LOGI(TAG, "Device authorization completed");
                    next_fetch_mono_s = 0;
                    break;
                } else if (res.state == okou::PollState::slow_down) {
                    poll_interval = std::min(30, poll_interval + 5);
                } else if (res.state == okou::PollState::denied ||
                           res.state == okou::PollState::expired) {
                    ESP_LOGW(TAG, "Device code denied or expired");
                    break;
                }
            }
            continue;
        }

        // Phase 2: Refresh token proactively if expiring within 90 seconds
        const std::int64_t wall_now = static_cast<std::int64_t>(std::time(nullptr));
        if (wall_now > 1700000000LL && tokens.expires_at > 0 && wall_now + 90 >= tokens.expires_at) {
            ESP_LOGI(TAG, "Proactively refreshing access token");
            okou::Tokens refreshed;
            okou::Error refresh_err;
            if (oauth.refresh(tokens, refreshed, refresh_err)) {
                tokens = std::move(refreshed);
                oauth.save(tokens);
                mcp.set_tokens(tokens);
            } else if (refresh_err.is_transport()) {
                ESP_LOGW(TAG, "Proactive token refresh transient error: %s",
                         refresh_err.message.c_str());
                vTaskDelay(pdMS_TO_TICKS(5000));
                continue;
            } else {
                ESP_LOGW(TAG, "Token refresh failed (HTTP %ld): %s", refresh_err.status,
                         refresh_err.message.c_str());
                okou::web::clear_subscriptions();
                tokens = {};
                has_loaded_once = false;
                continue;
            }
        }

        // Phase 3: Poll Okou MCP `list_subscriptions` + optional EspHub online stats
        const int64_t mono_s = esp_timer_get_time() / 1000000LL;
        if (g_want_refresh.exchange(false) || mono_s >= next_fetch_mono_s) {
            auto result = mcp.list_subscriptions();
            if (!result.error.ok()) {
                okou::web::sync_failed();
                ++consecutive_sync_errors;
                ESP_LOGW(TAG, "MCP list_subscriptions failed (HTTP %ld, err=%d, streak=%d): %s",
                         result.error.status, result.error.transport_err, consecutive_sync_errors,
                         result.error.message.c_str());
                if ((!has_loaded_once || consecutive_sync_errors >= 5) && okou::bsp::lvgl_lock(200)) {
                    g_ui->show_error("MCP SYNC ERROR", result.error.message);
                    okou::bsp::lvgl_unlock();
                }
                next_fetch_mono_s = (esp_timer_get_time() / 1000000LL) + 20;
            } else if (result.status == 401) {
                okou::web::sync_failed();
                ESP_LOGW(TAG, "MCP returned HTTP 401; attempting token refresh");
                okou::Tokens refreshed;
                okou::Error refresh_err;
                if (oauth.refresh(tokens, refreshed, refresh_err)) {
                    tokens = std::move(refreshed);
                    oauth.save(tokens);
                    mcp.set_tokens(tokens);
                    next_fetch_mono_s = 0;
                } else if (refresh_err.is_transport()) {
                    ESP_LOGW(TAG, "401 token refresh transient error: %s",
                             refresh_err.message.c_str());
                    next_fetch_mono_s = (esp_timer_get_time() / 1000000LL) + 20;
                } else {
                    okou::web::clear_subscriptions();
                    tokens = {};
                    has_loaded_once = false;
                }
            } else {
                if (!local_cfg.esphub_stats_url.empty()) {
                    esphub_stats = fetch_esphub_stats(http, local_cfg, esphub_stats);
                } else {
                    esphub_stats = {};
                }
                okou::web::update_data(result.subscriptions, esphub_stats, result.status == 200);
                if (result.status == 200) {
                    has_loaded_once = true;
                    consecutive_sync_errors = 0;
                    if (okou::bsp::lvgl_lock(250)) {
                        g_ui->update_esphub_stats(esphub_stats);
                        g_ui->show_subscriptions(result.subscriptions);
                        okou::bsp::lvgl_unlock();
                    }
                    next_fetch_mono_s = (esp_timer_get_time() / 1000000LL) + POLL_INTERVAL_SEC;
                } else {
                    ++consecutive_sync_errors;
                    if (okou::bsp::lvgl_lock(250)) {
                        g_ui->update_esphub_stats(esphub_stats);
                        if (!has_loaded_once || consecutive_sync_errors >= 3) {
                            const auto detail = "MCP returned HTTP " + std::to_string(result.status);
                            g_ui->show_error("SUBSCRIPTION SYNC FAILED", detail);
                        }
                        okou::bsp::lvgl_unlock();
                    }
                    next_fetch_mono_s = (esp_timer_get_time() / 1000000LL) + 20;
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

} // namespace

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "Okou Pulse %s booting on Waveshare ESP32-S3-Touch-LCD-3.49B", OKOU_APP_VERSION_STR);

    // 1. Start EspHub SDK + managed Wi-Fi (keeps OTA & remote logs always alive)
    setenv("TZ", "CST-8", 1);
    tzset();
    ESP_ERROR_CHECK(eh_agent_start());
    ESP_ERROR_CHECK(eh_manage_wifi());
    register_esphub_commands();

    // 2. Mount /data LittleFS & load persisted config overrides
    okou::storage::mount_data_partition();
    {
        std::lock_guard<std::mutex> lk(g_state_mtx);
        okou::storage::load_config_overrides(g_cfg);
    }

    // 3. Init Waveshare 3.49B AXS15231B landscape display + touch + LVGL
    bool init_flip = false;
    bool init_dual = true;
    bool init_esphub = false;
    {
        std::lock_guard<std::mutex> lk(g_state_mtx);
        init_flip = g_cfg.flip_180;
        init_dual = g_cfg.dual_ring;
        init_esphub = !g_cfg.esphub_stats_url.empty();
    }

    if (!okou::bsp::init(init_flip)) {
        ESP_LOGE(TAG, "Display BSP init failed");
        return;
    }

    okou::UiCallbacks callbacks;
    callbacks.on_retry_auth = []() { g_want_reauth.store(true); };
    callbacks.on_refresh = []() { g_want_refresh.store(true); };
    callbacks.on_reauth = []() { g_want_reauth.store(true); };
    callbacks.on_toggle_flip = []() {
        bool flipped = false;
        {
            std::lock_guard<std::mutex> lk(g_state_mtx);
            g_cfg.flip_180 = !g_cfg.flip_180;
            flipped = g_cfg.flip_180;
            okou::storage::save_config_overrides(g_cfg);
        }
        okou::bsp::set_flip_180(flipped);
    };

    if (okou::bsp::lvgl_lock(-1)) {
        g_ui = std::make_unique<okou::PulseUI>(std::move(callbacks));
        g_ui->init();
        g_ui->set_dual_ring(init_dual);
        okou::EspHubStats init_stats;
        init_stats.configured = init_esphub;
        g_ui->update_esphub_stats(init_stats);
        g_ui->show_booting("CONNECTING WI-FI...");
        g_ui->update_system(okou::bsp::poll_system_status());
        okou::bsp::lvgl_unlock();
    }

    // Turn on backlight cleanly after first LVGL frame is ready
    vTaskDelay(pdMS_TO_TICKS(60));
    okou::bsp::set_backlight(92);

    okou::web::start();

    // 4. Start hardware status/button loop and Okou OAuth + MCP background worker
    xTaskCreatePinnedToCore(status_and_button_task, "sys_poll", 6144, nullptr, 3, nullptr, 0);
    xTaskCreatePinnedToCore(okou_worker_task, "okou_net", 12288, nullptr, 4, nullptr, 0);
}
