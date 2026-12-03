// SPDX-License-Identifier: MIT
#pragma once

#include "lvgl.h"
#include "okou_types.hpp"
#include <functional>
#include <string>
#include <vector>

namespace okou {

struct UiCallbacks {
    std::function<void()> on_retry_auth;
    std::function<void()> on_refresh;
    std::function<void()> on_reauth;
    std::function<void()> on_toggle_flip;
};

class PulseUI {
  public:
    explicit PulseUI(UiCallbacks callbacks);

    void init();
    void set_dual_ring(bool dual);
    bool dual_ring() const { return dual_ring_; }

    void update_system(const SystemStatus &status);
    void update_esphub_stats(const EspHubStats &stats);
    void show_booting(const std::string &headline);
    void show_login(const DeviceCode &code, int remaining_sec);
    void show_error(const std::string &title, const std::string &detail);
    void show_subscriptions(const std::vector<SubscriptionInfo> &subs);
    void refresh_countdowns();

  private:
    void init_matrix_canvas();
    void step_matrix();
    void build_status_bar();
    void clear_content();
    void render_dashboard();
    void build_esphub_panel();
    void refresh_esphub_panel();
    void update_scroll_thumb();

    UiCallbacks cb_;
    bool dual_ring_ = true;
    ScreenMode mode_ = ScreenMode::booting;
    SystemStatus sys_{};
    EspHubStats esphub_stats_{};
    DeviceCode current_code_{};
    int login_remaining_sec_ = 0;
    std::string error_title_;
    std::string error_detail_;
    std::vector<SubscriptionInfo> subs_;

    // LVGL widgets
    void *matrix_buf_ = nullptr;
    lv_obj_t *matrix_canvas_ = nullptr;
    lv_obj_t *status_dot_ = nullptr;
    lv_obj_t *clock_lbl_ = nullptr;
    lv_obj_t *wifi_bar_[3] = {nullptr, nullptr, nullptr};
    lv_obj_t *batt_lbl_ = nullptr;
    lv_obj_t *batt_fill_ = nullptr;
    lv_obj_t *content_layer_ = nullptr;
    lv_obj_t *carousel_ = nullptr;
    lv_obj_t *scroll_thumb_ = nullptr;
    lv_obj_t *login_timer_lbl_ = nullptr;
    lv_obj_t *esphub_panel_ = nullptr;
    lv_obj_t *esphub_dot_ = nullptr;
    lv_obj_t *esphub_rate_lbl_ = nullptr;
    lv_obj_t *esphub_online_lbl_ = nullptr;
    lv_obj_t *esphub_total_lbl_ = nullptr;
    lv_obj_t *esphub_bar_fill_ = nullptr;

    std::vector<lv_obj_t *> reset_labels_;
};

} // namespace okou
