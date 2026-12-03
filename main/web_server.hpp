// SPDX-License-Identifier: MIT
#pragma once
#include "okou_types.hpp"
namespace okou::web {
void start();
void update_system(const SystemStatus &status);
void update_data(const std::vector<SubscriptionInfo> &subs, const EspHubStats &hub, bool ok);
void sync_failed();
void clear_subscriptions();
}
