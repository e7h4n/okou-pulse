// SPDX-License-Identifier: MIT
#pragma once

#include "http_client.hpp"
#include "okou_types.hpp"
#include <string>
#include <vector>

namespace okou {

struct SubscriptionResult {
    std::vector<SubscriptionInfo> subscriptions;
    long status = 200;
    Error error;
};

class McpClient {
  public:
    McpClient(Config config, Http &http, Tokens tokens);

    void set_config(Config config);
    void set_tokens(Tokens tokens);
    SubscriptionResult list_subscriptions();

    static std::int64_t parse_iso8601_utc(const std::string &iso);
    static std::string format_countdown(std::int64_t target_epoch, std::int64_t now_epoch);

  private:
    Json call_tool(const std::string &name, Json arguments, long &status, Error &err);

    Config config_;
    Http &http_;
    Tokens tokens_;
};

} // namespace okou
