// SPDX-License-Identifier: MIT
#include "web_page.hpp"
#include <cassert>
#include <limits>
int main() {
    setenv("TZ", "CST-8", 1); tzset();
    okou::SubscriptionInfo s;
    s.active = true; s.provider = okou::ProviderKind::claude;
    s.email = "PRIVATE_EMAIL"; s.id = "PRIVATE_ID";
    s.five_hour.present = true; s.five_hour.remaining_percent = 72.4f;
    okou::SubscriptionInfo inactive; inactive.provider = okou::ProviderKind::codex;
    okou::EspHubStats hub; hub.configured = true; hub.loaded = true; hub.online_count = 4;
    const auto html = okou::web::page({s, inactive}, hub, {}, 1800000000, 1799999940, true);
    assert(html.find("CLAUDE") != std::string::npos);
    assert(html.find("CODEX") == std::string::npos);
    assert(html.find("72%") != std::string::npos);
    assert(html.find(">4</div>") != std::string::npos);
    assert(html.find("60 秒") != std::string::npos);
    for (auto forbidden : {"<script", "setInterval", "fetch(", "http-equiv", "PRIVATE_EMAIL", "PRIVATE_ID"})
        assert(html.find(forbidden) == std::string::npos);
    assert(okou::web::percent(123) == "100");
    assert(okou::web::percent(-3) == "0");
    assert(okou::web::percent(std::numeric_limits<float>::quiet_NaN()) == "0");
    const auto empty = okou::web::page({}, {}, {}, 0, 0, false);
    assert(empty.find("等待订阅同步") != std::string::npos);
    assert(empty.find("尚未同步") != std::string::npos);
    hub.error = true;
    assert(okou::web::page({s}, hub, {}, 1800000000, 0, false).find("保留上次数据") != std::string::npos);
}
