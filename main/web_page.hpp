// SPDX-License-Identifier: MIT
#pragma once
#include "okou_types.hpp"
#include <algorithm>
#include <cmath>
#include <ctime>

namespace okou::web {
inline std::string escape(const std::string &s) {
    std::string out;
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '\"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out += c;
        }
    }
    return out;
}
inline std::string percent(float v) {
    return std::to_string(std::isfinite(v) ? static_cast<int>(std::clamp(v, 0.0f, 100.0f) + 0.5f) : 0);
}
inline std::string window(const char *label, const QuotaWindow &q) {
    if (!q.present) return std::string("<p>") + label + " · —</p>";
    const auto p = percent(q.remaining_percent);
    return std::string("<p>") + label + " · 剩余 <strong>" + p + "%</strong></p><meter min=\"0\" max=\"100\" value=\"" + p + "\">" + p + "%</meter>";
}
inline std::string page(const std::vector<SubscriptionInfo> &subs, const EspHubStats &hub,
                        const SystemStatus &sys, std::time_t now, std::time_t updated, bool sync_ok) {
    char clock[40] = "等待时间同步", date[40] = "";
    std::tm local{};
    if (now > 1700000000 && localtime_r(&now, &local)) {
        std::strftime(clock, sizeof(clock), "%H:%M", &local);
        std::strftime(date, sizeof(date), "%Y/%m/%d %a · UTC+8", &local);
    }
    std::string html = R"HTML(<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Okou Pulse</title><style>
:root{color-scheme:dark;font-family:system-ui,sans-serif;background:#030c08;color:#edfff3}body{max-width:1100px;margin:0 auto;padding:36px 20px}header,footer{color:#8da99a}h1{font-size:20px;letter-spacing:.12em}main{display:grid;grid-template-columns:repeat(auto-fit,minmax(175px,1fr));gap:14px;margin:28px 0}.card{background:#0b1c13;border-radius:18px;padding:24px 18px;min-height:195px;text-align:center}h2{font-size:14px;letter-spacing:.08em;color:#a8c9b6}p{font-size:13px;color:#abc1b4}strong{color:#e4ffec}meter{width:100%;height:12px;accent-color:#49dd89}.big{font-size:52px;font-weight:600;margin:26px 0 12px;color:#5be699}a{color:#a1efbe}footer{font-size:12px;line-height:1.8}.warn{color:#f0bd80}</style><header><h1>OKOU PULSE</h1><p>Touch-LCD-3.49B · 屏幕数据快照</p></header><main>)HTML";
    for (const auto &s : subs) {
        if (!s.active) continue;
        const char *name = s.provider == ProviderKind::claude ? "CLAUDE" : s.provider == ProviderKind::codex ? "CODEX" : s.provider == ProviderKind::gemini ? "GEMINI" : "SUBSCRIPTION";
        html += std::string("<section class=\"card\"><h2>") + name + "</h2>";
        html += window("5h", s.five_hour) + window("7d", s.weekly);
        if (s.next_reset_epoch > 0 && now > 1700000000) {
            const auto mins = std::max<std::int64_t>(0, (s.next_reset_epoch - now) / 60);
            html += "<p>下次重置 · " + std::to_string(mins / 60) + "h " + std::to_string(mins % 60) + "m</p>";
        }
        if (s.needs_reconnect) html += "<p class=\"warn\">需要重新连接</p>";
        html += "</section>";
    }
    if (subs.empty()) html += "<section class=\"card\"><h2>订阅</h2><p>等待订阅同步；如需登录，请查看设备屏幕。</p></section>";
    html += "<section class=\"card\"><h2>ESPHUB</h2><div class=\"big\">";
    html += hub.configured && hub.loaded ? std::to_string(hub.online_count) : "—";
    html += "</div><p>在线设备</p>";
    if (hub.error) html += "<p class=\"warn\">同步失败，保留上次数据</p>";
    html += "</section><section class=\"card\"><h2>时间 / 状态</h2><div class=\"big\">" + std::string(clock) + "</div><p>" + date + "</p><p>Wi-Fi · ";
    html += sys.wifi_connected ? std::to_string(sys.wifi_rssi) + " dBm" : "未连接";
    html += " · 电池 ";
    html += sys.battery_percent >= 0 ? std::to_string(sys.battery_percent) + "%" : "—";
    if (sys.charging) html += " ⚡";
    html += "</p></section></main><footer>";
    if (!sync_ok) html += "<span class=\"warn\">订阅尚未同步或最近同步失败。</span><br>";
    if (updated > 0) html += "额度快照距今 " + std::to_string(std::max<std::time_t>(0, now - updated)) + " 秒。<br>";
    html += "页面与时钟不会自动刷新；<a href=\"/\">手动刷新快照</a>。设备仍按原有频率同步。<br>Okou Pulse " OKOU_APP_VERSION_STR "</footer></html>";
    return html;
}
} // namespace okou::web
