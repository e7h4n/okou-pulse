// SPDX-License-Identifier: MIT
// Pixel-faithful 640x172 LVGL UI matching the approved Okou Pulse v3 website design:
//   - Authentic mirrored half-width Katakana Matrix digital rain background
//   - Minimal 22px status bar (OKOU · clock · Wi-Fi · battery, zero secondary text)
//   - Concentric Dual (5h inner / 7d outer) or Single rings with 76° bottom gap reset countdown
//   - Official Claude / Codex / Gemini 30x30 RGBA logos centered inside each ring
//   - Distinct Matrix-green 4-corner HUD targeting brackets + 12 o'clock beacon for active subs
//   - Auto-centered when <= 5 subscriptions, smooth horizontal touch-swipe when >= 6
#include "ui.hpp"
#include "assets/brand_logos.h"
#include "assets/matrix_font.h"
#include "display_bsp.hpp"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "lvgl.h"
#include "mcp_client.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace okou {
namespace {

constexpr int W = bsp::LCD_LANDSCAPE_W; // 640
constexpr int H = bsp::LCD_LANDSCAPE_H; // 172
constexpr int TOPBAR_H = 22;
constexpr int BODY_H = H - TOPBAR_H;    // 150

// Authentic Matrix rain grid on 640x172 canvas (10px column spacing -> 64 columns, 17 rows)
constexpr int M_COL_W = 10;
constexpr int M_ROW_H = 10;
constexpr int M_COLS = W / M_COL_W; // 64
constexpr int M_ROWS = H / M_ROW_H; // 17

struct MatrixDrop {
    int16_t head_row;
    uint8_t trail_len;
    uint8_t tick_div;
    uint8_t tick_acc;
    uint8_t glyphs[M_ROWS];
};

MatrixDrop g_drops[M_COLS];
lv_color_t g_matrix_bg;
lv_color_t g_matrix_head;
lv_color_t g_matrix_shades[8];

inline uint32_t fast_rand() {
    static uint32_t s = 0x5A17C391U;
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

void init_matrix_state() {
    g_matrix_bg = lv_color_make(2, 8, 5);
    g_matrix_head = lv_color_make(215, 255, 228);
    // 8 phosphor emerald decay shades (bright -> faint)
    g_matrix_shades[0] = lv_color_make(57, 255, 122);
    g_matrix_shades[1] = lv_color_make(28, 222, 95);
    g_matrix_shades[2] = lv_color_make(10, 176, 68);
    g_matrix_shades[3] = lv_color_make(4, 134, 48);
    g_matrix_shades[4] = lv_color_make(2, 96, 34);
    g_matrix_shades[5] = lv_color_make(2, 66, 23);
    g_matrix_shades[6] = lv_color_make(2, 42, 16);
    g_matrix_shades[7] = lv_color_make(2, 24, 10);

    for (int c = 0; c < M_COLS; ++c) {
        g_drops[c].head_row = static_cast<int16_t>(-static_cast<int>(fast_rand() % (M_ROWS + 12)));
        g_drops[c].trail_len = static_cast<uint8_t>(6 + (fast_rand() % 9));
        g_drops[c].tick_div = static_cast<uint8_t>(1 + (fast_rand() % 3));
        g_drops[c].tick_acc = static_cast<uint8_t>(fast_rand() % 3);
        for (int r = 0; r < M_ROWS; ++r) {
            g_drops[c].glyphs[r] = static_cast<uint8_t>(fast_rand() % MATRIX_GLYPH_COUNT);
        }
    }
}

void draw_glyph_to_buf(lv_color_t *buf, int x0, int y0, uint8_t glyph_idx, lv_color_t col) {
    const uint8_t *rows = MATRIX_FONT_8X10[glyph_idx % MATRIX_GLYPH_COUNT];
    for (int dy = 0; dy < MATRIX_GLYPH_H; ++dy) {
        const int y = y0 + dy;
        if (y < 0 || y >= H) continue;
        const uint8_t bits = rows[dy];
        if (!bits) continue;
        lv_color_t *dst = buf + y * W + x0;
        for (int dx = 0; dx < MATRIX_GLYPH_W; ++dx) {
            if (bits & (0x80U >> dx)) {
                dst[dx] = col;
            }
        }
    }
}

lv_color_t provider_ring_color(ProviderKind kind) {
    switch (kind) {
        case ProviderKind::claude: return lv_color_hex(0xE07A5F);
        case ProviderKind::codex:  return lv_color_hex(0x34D399);
        case ProviderKind::gemini: return lv_color_hex(0x7AA2FF);
        default:                   return lv_color_hex(0xDAFA8C);
    }
}

lv_color_t quota_color(float remaining, ProviderKind kind, bool is_inner) {
    if (remaining <= 15.0f) return lv_color_hex(0xFB7185);
    if (remaining <= 32.0f) return lv_color_hex(0xF0BD80);
    if (is_inner)           return lv_color_hex(0xDAFA8C);
    return provider_ring_color(kind);
}

const lv_img_dsc_t *provider_logo(ProviderKind kind) {
    switch (kind) {
        case ProviderKind::claude: return &logo_claude_30;
        case ProviderKind::codex:  return &logo_codex_30;
        case ProviderKind::gemini: return &logo_gemini_30;
        default:                   return &logo_codex_30;
    }
}

const char *provider_name(ProviderKind kind) {
    switch (kind) {
        case ProviderKind::claude: return "Claude";
        case ProviderKind::codex:  return "Codex";
        case ProviderKind::gemini: return "Gemini";
        default:                   return "Okou";
    }
}

lv_obj_t *make_clean_box(lv_obj_t *parent, lv_coord_t w, lv_coord_t h) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(o, w, h);
    return o;
}

// 4-corner Matrix HUD targeting brackets for active subscription tile (118 x 134)
const lv_point_t kCornerTL[3] = {{3, 15}, {3, 3}, {15, 3}};
const lv_point_t kCornerTR[3] = {{103, 3}, {115, 3}, {115, 15}};
const lv_point_t kCornerBL[3] = {{3, 119}, {3, 131}, {15, 131}};
const lv_point_t kCornerBR[3] = {{103, 131}, {115, 131}, {115, 119}};

void add_corner_bracket(lv_obj_t *parent, const lv_point_t *pts) {
    lv_obj_t *ln = lv_line_create(parent);
    lv_line_set_points(ln, pts, 3);
    lv_obj_set_style_line_width(ln, 2, 0);
    lv_obj_set_style_line_color(ln, lv_color_hex(0x39FF7A), 0);
    lv_obj_set_style_line_rounded(ln, true, 0);
    lv_obj_clear_flag(ln, LV_OBJ_FLAG_CLICKABLE);
}

} // namespace

PulseUI::PulseUI(UiCallbacks callbacks) : cb_(std::move(callbacks)) {}

void PulseUI::init() {
    lv_obj_t *scr = lv_scr_act();
    lv_obj_remove_style_all(scr);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(scr, W, H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x020805), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    init_matrix_canvas();
    build_status_bar();

    content_layer_ = make_clean_box(scr, W, BODY_H);
    lv_obj_set_pos(content_layer_, 0, TOPBAR_H);

    // Animate Matrix digital rain smoothly (~14 fps)
    lv_timer_create(
        [](lv_timer_t *t) {
            auto *self = static_cast<PulseUI *>(t->user_data);
            self->step_matrix();
        },
        70, this);
}

void PulseUI::init_matrix_canvas() {
    init_matrix_state();
    matrix_buf_ = heap_caps_malloc(W * H * sizeof(lv_color_t), MALLOC_CAP_SPIRAM);
    if (!matrix_buf_)
        return;

    matrix_canvas_ = lv_canvas_create(lv_scr_act());
    lv_canvas_set_buffer(matrix_canvas_, matrix_buf_, W, H, LV_IMG_CF_TRUE_COLOR);
    lv_obj_set_pos(matrix_canvas_, 0, 0);
    lv_obj_clear_flag(matrix_canvas_, LV_OBJ_FLAG_CLICKABLE);

    // Pre-warm 36 ticks so cascading Katakana columns are full on frame 1
    for (int i = 0; i < 36; ++i) {
        for (int c = 0; c < M_COLS; ++c) {
            auto &d = g_drops[c];
            if (++d.tick_acc >= d.tick_div) {
                d.tick_acc = 0;
                d.head_row++;
                if (d.head_row >= 0 && d.head_row < M_ROWS)
                    d.glyphs[d.head_row] = static_cast<uint8_t>(fast_rand() % MATRIX_GLYPH_COUNT);
                if (d.head_row - static_cast<int>(d.trail_len) > M_ROWS) {
                    d.head_row = static_cast<int16_t>(-static_cast<int>(fast_rand() % 8));
                    d.trail_len = static_cast<uint8_t>(6 + (fast_rand() % 9));
                }
            }
        }
    }
    step_matrix();
}

void PulseUI::step_matrix() {
    if (!matrix_buf_ || !matrix_canvas_)
        return;
    auto *buf = static_cast<lv_color_t *>(matrix_buf_);

    // Fast fill dark Matrix emerald-black background
    const lv_color_t bg = g_matrix_bg;
    const size_t total = W * H;
    for (size_t i = 0; i < total; ++i) {
        buf[i] = bg;
    }

    for (int c = 0; c < M_COLS; ++c) {
        auto &d = g_drops[c];
        if (++d.tick_acc >= d.tick_div) {
            d.tick_acc = 0;
            d.head_row++;
            if (d.head_row >= 0 && d.head_row < M_ROWS) {
                d.glyphs[d.head_row] = static_cast<uint8_t>(fast_rand() % MATRIX_GLYPH_COUNT);
            }
            if (d.head_row - static_cast<int>(d.trail_len) > M_ROWS) {
                d.head_row = static_cast<int16_t>(-static_cast<int>(fast_rand() % 10));
                d.trail_len = static_cast<uint8_t>(6 + (fast_rand() % 9));
                d.tick_div = static_cast<uint8_t>(1 + (fast_rand() % 3));
            }
        }
        // Subtle authentic mid-trail glyph shimmer
        if ((fast_rand() & 15U) == 0U) {
            d.glyphs[fast_rand() % M_ROWS] = static_cast<uint8_t>(fast_rand() % MATRIX_GLYPH_COUNT);
        }

        const int x0 = c * M_COL_W + 1;
        for (int age = 0; age <= static_cast<int>(d.trail_len); ++age) {
            const int r = d.head_row - age;
            if (r < 0 || r >= M_ROWS) continue;
            lv_color_t col;
            if (age == 0) {
                col = g_matrix_head;
            } else {
                const int idx = std::min(7, (age * 7) / std::max<int>(1, d.trail_len));
                col = g_matrix_shades[idx];
            }
            draw_glyph_to_buf(buf, x0, r * M_ROW_H + 1, d.glyphs[r], col);
        }
    }
    lv_obj_invalidate(matrix_canvas_);
}

void PulseUI::build_status_bar() {
    lv_obj_t *bar = make_clean_box(lv_scr_act(), W, TOPBAR_H);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x020906), 0);
    lv_obj_set_style_bg_opa(bar, 215, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, lv_color_hex(0x164D2B), 0);

    // Tap top-left OKOU to trigger immediate manual refresh
    lv_obj_t *left_btn = make_clean_box(bar, 96, TOPBAR_H);
    lv_obj_set_pos(left_btn, 0, 0);
    lv_obj_add_flag(left_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        left_btn,
        [](lv_event_t *e) {
            auto *self = static_cast<PulseUI *>(lv_event_get_user_data(e));
            if (self->cb_.on_refresh) self->cb_.on_refresh();
        },
        LV_EVENT_CLICKED, this);

    status_dot_ = make_clean_box(left_btn, 6, 6);
    lv_obj_set_pos(status_dot_, 12, 8);
    lv_obj_set_style_radius(status_dot_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(status_dot_, lv_color_hex(0x39FF7A), 0);
    lv_obj_set_style_bg_opa(status_dot_, LV_OPA_COVER, 0);

    lv_obj_t *brand = lv_label_create(left_btn);
    lv_label_set_text(brand, "OKOU");
    lv_obj_set_style_text_font(brand, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(brand, lv_color_hex(0xE9FFF1), 0);
    lv_obj_set_pos(brand, 24, 4);

    // Center clock (tap clock to flip 180 deg if mounted upside-down)
    clock_lbl_ = lv_label_create(bar);
    lv_label_set_text(clock_lbl_, "--:--");
    lv_obj_set_style_text_font(clock_lbl_, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(clock_lbl_, lv_color_hex(0xD7F5E1), 0);
    lv_obj_align(clock_lbl_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(clock_lbl_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        clock_lbl_,
        [](lv_event_t *e) {
            auto *self = static_cast<PulseUI *>(lv_event_get_user_data(e));
            if (self->cb_.on_toggle_flip) self->cb_.on_toggle_flip();
        },
        LV_EVENT_LONG_PRESSED, this);

    // Right: 3-bar crisp Wi-Fi RSSI indicator
    for (int i = 0; i < 3; ++i) {
        const int bh = 4 + i * 3;
        wifi_bar_[i] = make_clean_box(bar, 3, bh);
        lv_obj_set_pos(wifi_bar_[i], 548 + i * 5, 16 - bh);
        lv_obj_set_style_radius(wifi_bar_[i], 1, 0);
        lv_obj_set_style_bg_color(wifi_bar_[i], lv_color_hex(0x39FF7A), 0);
        lv_obj_set_style_bg_opa(wifi_bar_[i], LV_OPA_COVER, 0);
    }

    // Battery percentage + icon
    batt_lbl_ = lv_label_create(bar);
    lv_label_set_text(batt_lbl_, "--%");
    lv_obj_set_style_text_font(batt_lbl_, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(batt_lbl_, lv_color_hex(0xCDE8D6), 0);
    lv_obj_set_width(batt_lbl_, 36);
    lv_obj_set_style_text_align(batt_lbl_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(batt_lbl_, 566, 4);

    lv_obj_t *batt_shell = make_clean_box(bar, 20, 10);
    lv_obj_set_pos(batt_shell, 606, 6);
    lv_obj_set_style_radius(batt_shell, 2, 0);
    lv_obj_set_style_border_width(batt_shell, 1, 0);
    lv_obj_set_style_border_color(batt_shell, lv_color_hex(0x8FB59F), 0);

    lv_obj_t *batt_nub = make_clean_box(bar, 2, 4);
    lv_obj_set_pos(batt_nub, 626, 9);
    lv_obj_set_style_bg_color(batt_nub, lv_color_hex(0x8FB59F), 0);
    lv_obj_set_style_bg_opa(batt_nub, LV_OPA_COVER, 0);

    batt_fill_ = make_clean_box(batt_shell, 12, 6);
    lv_obj_set_pos(batt_fill_, 2, 2);
    lv_obj_set_style_radius(batt_fill_, 1, 0);
    lv_obj_set_style_bg_color(batt_fill_, lv_color_hex(0x39FF7A), 0);
    lv_obj_set_style_bg_opa(batt_fill_, LV_OPA_COVER, 0);
}

void PulseUI::set_dual_ring(bool dual) {
    if (dual_ring_ == dual)
        return;
    dual_ring_ = dual;
    if (mode_ == ScreenMode::dashboard)
        render_dashboard();
    else if (mode_ == ScreenMode::detail && detail_index_ < subs_.size())
        render_detail(detail_index_);
}

void PulseUI::update_system(const SystemStatus &status) {
    sys_ = status;

    if (status_dot_) {
        lv_color_t dot = !sys_.wifi_connected ? lv_color_hex(0xFB7185)
                         : (mode_ == ScreenMode::login ? lv_color_hex(0xF0BD80)
                                                       : lv_color_hex(0x39FF7A));
        lv_obj_set_style_bg_color(status_dot_, dot, 0);
    }

    if (clock_lbl_) {
        const std::time_t now = std::time(nullptr);
        if (now > 1700000000LL) {
            std::tm local{};
            localtime_r(&now, &local);
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%02d:%02d", local.tm_hour, local.tm_min);
            lv_label_set_text(clock_lbl_, buf);
        } else {
            lv_label_set_text(clock_lbl_, "--:--");
        }
    }

    // Wi-Fi 3-bar signal strength
    const int bars = !sys_.wifi_connected ? 0
                     : (sys_.wifi_rssi >= -62 ? 3 : (sys_.wifi_rssi >= -76 ? 2 : 1));
    for (int i = 0; i < 3; ++i) {
        if (!wifi_bar_[i]) continue;
        lv_color_t c = (bars == 0) ? lv_color_hex(0xFB7185)
                       : (i < bars ? lv_color_hex(0x39FF7A) : lv_color_hex(0x1F3B2B));
        lv_obj_set_style_bg_color(wifi_bar_[i], c, 0);
    }

    // Battery level
    if (batt_lbl_ && batt_fill_) {
        if (sys_.battery_percent >= 0) {
            const int pct = std::clamp(sys_.battery_percent, 0, 100);
            char btxt[16];
            std::snprintf(btxt, sizeof(btxt), "%d%%", pct);
            lv_label_set_text(batt_lbl_, btxt);
            const int w = std::max(1, (16 * pct) / 100);
            lv_obj_set_width(batt_fill_, w);
            lv_color_t bc = sys_.charging ? lv_color_hex(0x39FF7A)
                            : (sys_.battery_percent <= 15 ? lv_color_hex(0xFB7185)
                               : (sys_.battery_percent <= 30 ? lv_color_hex(0xF0BD80)
                                                             : lv_color_hex(0x39FF7A)));
            lv_obj_set_style_bg_color(batt_fill_, bc, 0);
        } else {
            lv_label_set_text(batt_lbl_, "--%");
            lv_obj_set_width(batt_fill_, 1);
        }
    }
}

void PulseUI::clear_content() {
    if (!content_layer_)
        return;
    lv_obj_clean(content_layer_);
    carousel_ = nullptr;
    scroll_thumb_ = nullptr;
    login_timer_lbl_ = nullptr;
    reset_labels_.clear();
}

void PulseUI::show_booting(const std::string &headline) {
    mode_ = ScreenMode::booting;
    clear_content();

    lv_obj_t *card = make_clean_box(content_layer_, 320, 62);
    lv_obj_center(card);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x030D08), 0);
    lv_obj_set_style_bg_opa(card, 225, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x287A45), 0);

    lv_obj_t *lbl = lv_label_create(card);
    lv_label_set_text(lbl, headline.c_str());
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0x39FF7A), 0);
    lv_obj_center(lbl);
}

void PulseUI::show_login(const DeviceCode &code, int remaining_sec) {
    const bool same = (mode_ == ScreenMode::login && current_code_.user_code == code.user_code);
    current_code_ = code;
    login_remaining_sec_ = std::max(0, remaining_sec);

    if (same && login_timer_lbl_) {
        char tbuf[24];
        std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", login_remaining_sec_ / 60,
                      login_remaining_sec_ % 60);
        lv_label_set_text(login_timer_lbl_, tbuf);
        return;
    }

    mode_ = ScreenMode::login;
    clear_content();

    lv_obj_t *panel = make_clean_box(content_layer_, W, BODY_H);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x020A06), 0);
    lv_obj_set_style_bg_opa(panel, 210, 0);

    // Left: Crisp QR code (verification_uri_complete preferred, else verification_uri)
    const std::string qr_url =
        !code.verification_uri_complete.empty() ? code.verification_uri_complete : code.verification_uri;
    lv_obj_t *qr_frame = make_clean_box(panel, 118, 118);
    lv_obj_set_pos(qr_frame, 18, 16);
    lv_obj_set_style_radius(qr_frame, 10, 0);
    lv_obj_set_style_bg_color(qr_frame, lv_color_hex(0xECFFF2), 0);
    lv_obj_set_style_bg_opa(qr_frame, LV_OPA_COVER, 0);

    lv_obj_t *qr = lv_qrcode_create(qr_frame, 104, lv_color_hex(0x020805), lv_color_hex(0xECFFF2));
    lv_qrcode_update(qr, qr_url.c_str(), qr_url.size());
    lv_obj_center(qr);

    // Center: Big glowing user_code + verification URI
    lv_obj_t *instruction = lv_label_create(panel);
    lv_label_set_text(instruction, "Scan and select your workspace");
    lv_obj_set_style_text_font(instruction, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(instruction, lv_color_hex(0xE6F7EC), 0);
    lv_obj_set_pos(instruction, 156, 12);

    lv_obj_t *code_lbl = lv_label_create(panel);
    lv_label_set_text(code_lbl, code.user_code.c_str());
    lv_obj_set_style_text_font(code_lbl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(code_lbl, lv_color_hex(0x39FF7A), 0);
    lv_obj_set_pos(code_lbl, 156, 38);

    lv_obj_t *url_lbl = lv_label_create(panel);
    lv_label_set_text(url_lbl, code.verification_uri.c_str());
    lv_obj_set_style_text_font(url_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(url_lbl, lv_color_hex(0xE6F7EC), 0);
    lv_obj_set_width(url_lbl, 330);
    lv_label_set_long_mode(url_lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_pos(url_lbl, 156, 80);

    // Right: Expiry countdown + Retry button
    lv_obj_t *div = make_clean_box(panel, 1, 106);
    lv_obj_set_pos(div, 504, 22);
    lv_obj_set_style_bg_color(div, lv_color_hex(0x1E5433), 0);
    lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);

    login_timer_lbl_ = lv_label_create(panel);
    char tbuf[24];
    std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", login_remaining_sec_ / 60,
                  login_remaining_sec_ % 60);
    lv_label_set_text(login_timer_lbl_, tbuf);
    lv_obj_set_style_text_font(login_timer_lbl_, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(login_timer_lbl_, lv_color_hex(0xF0BD80), 0);
    lv_obj_set_pos(login_timer_lbl_, 524, 34);

    lv_obj_t *retry_btn = make_clean_box(panel, 96, 32);
    lv_obj_set_pos(retry_btn, 522, 86);
    lv_obj_set_style_radius(retry_btn, 8, 0);
    lv_obj_set_style_bg_color(retry_btn, lv_color_hex(0x0E2F1B), 0);
    lv_obj_set_style_bg_opa(retry_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(retry_btn, 1, 0);
    lv_obj_set_style_border_color(retry_btn, lv_color_hex(0x39FF7A), 0);
    lv_obj_add_flag(retry_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        retry_btn,
        [](lv_event_t *e) {
            auto *self = static_cast<PulseUI *>(lv_event_get_user_data(e));
            if (self->cb_.on_retry_auth) self->cb_.on_retry_auth();
        },
        LV_EVENT_CLICKED, this);

    lv_obj_t *rtxt = lv_label_create(retry_btn);
    lv_label_set_text(rtxt, "NEW CODE");
    lv_obj_set_style_text_font(rtxt, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(rtxt, lv_color_hex(0x7DFFAA), 0);
    lv_obj_center(rtxt);
}

void PulseUI::show_error(const std::string &title, const std::string &detail) {
    mode_ = ScreenMode::error_view;
    error_title_ = title;
    error_detail_ = detail;
    clear_content();

    lv_obj_t *panel = make_clean_box(content_layer_, W, BODY_H);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x070B09), 0);
    lv_obj_set_style_bg_opa(panel, 222, 0);

    lv_obj_t *tlbl = lv_label_create(panel);
    lv_label_set_text(tlbl, title.c_str());
    lv_obj_set_style_text_font(tlbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(tlbl, lv_color_hex(0xFB7185), 0);
    lv_obj_set_pos(tlbl, 24, 24);

    lv_obj_t *dlbl = lv_label_create(panel);
    lv_label_set_text(dlbl, detail.c_str());
    lv_obj_set_style_text_font(dlbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(dlbl, lv_color_hex(0xC2D9CA), 0);
    lv_obj_set_width(dlbl, 460);
    lv_label_set_long_mode(dlbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(dlbl, 24, 54);

    lv_obj_t *btn = make_clean_box(panel, 106, 36);
    lv_obj_set_pos(btn, 510, 56);
    lv_obj_set_style_radius(btn, 8, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x0F331E), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(0x39FF7A), 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        btn,
        [](lv_event_t *e) {
            auto *self = static_cast<PulseUI *>(lv_event_get_user_data(e));
            if (self->cb_.on_retry_auth) self->cb_.on_retry_auth();
        },
        LV_EVENT_CLICKED, this);

    lv_obj_t *btxt = lv_label_create(btn);
    lv_label_set_text(btxt, "RETRY");
    lv_obj_set_style_text_font(btxt, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(btxt, lv_color_hex(0x7DFFAA), 0);
    lv_obj_center(btxt);
}

void PulseUI::show_subscriptions(const std::vector<SubscriptionInfo> &subs) {
    subs_ = subs;
    if (mode_ == ScreenMode::detail && detail_index_ < subs_.size()) {
        render_detail(detail_index_);
    } else {
        render_dashboard();
    }
}

void PulseUI::render_dashboard() {
    mode_ = ScreenMode::dashboard;
    clear_content();

    if (subs_.empty()) {
        show_booting("NO SUBSCRIPTIONS");
        return;
    }

    const bool overflow = subs_.size() > 5;

    carousel_ = lv_obj_create(content_layer_);
    lv_obj_remove_style_all(carousel_);
    lv_obj_set_size(carousel_, W, BODY_H - (overflow ? 8 : 0));
    lv_obj_set_pos(carousel_, 0, 0);
    lv_obj_set_flex_flow(carousel_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(carousel_, overflow ? LV_FLEX_ALIGN_START : LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(carousel_, 6, 0);
    lv_obj_set_style_pad_left(carousel_, 14, 0);
    lv_obj_set_style_pad_right(carousel_, 14, 0);
    lv_obj_set_scroll_dir(carousel_, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(carousel_, LV_SCROLLBAR_MODE_OFF);

    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));

    for (std::size_t i = 0; i < subs_.size(); ++i) {
        const auto &sub = subs_[i];
        lv_obj_t *tile = make_clean_box(carousel_, 118, 134);
        lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(tile, 14, 0);

        // Dark translucent scrim behind ring so Matrix rain stays legible without visual noise
        lv_obj_set_style_bg_color(tile, sub.active ? lv_color_hex(0x04170C) : lv_color_hex(0x020906), 0);
        lv_obj_set_style_bg_opa(tile, sub.active ? 218 : 196, 0);

        if (sub.active) {
            lv_obj_set_style_border_width(tile, 1, 0);
            lv_obj_set_style_border_color(tile, lv_color_hex(0x1D6A3B), 0);
            // 4-corner glowing Matrix HUD brackets
            add_corner_bracket(tile, kCornerTL);
            add_corner_bracket(tile, kCornerTR);
            add_corner_bracket(tile, kCornerBL);
            add_corner_bracket(tile, kCornerBR);

            // 12 o'clock active beacon (flanking ticks + bright phosphor core)
            lv_obj_t *tl = make_clean_box(tile, 7, 2);
            lv_obj_set_pos(tl, 43, 9);
            lv_obj_set_style_bg_color(tl, lv_color_hex(0x39FF7A), 0);
            lv_obj_set_style_bg_opa(tl, 175, 0);

            lv_obj_t *tr = make_clean_box(tile, 7, 2);
            lv_obj_set_pos(tr, 68, 9);
            lv_obj_set_style_bg_color(tr, lv_color_hex(0x39FF7A), 0);
            lv_obj_set_style_bg_opa(tr, 175, 0);

            lv_obj_t *beacon = make_clean_box(tile, 7, 7);
            lv_obj_set_pos(beacon, 55, 6);
            lv_obj_set_style_radius(beacon, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(beacon, lv_color_hex(0x39FF7A), 0);
            lv_obj_set_style_bg_opa(beacon, LV_OPA_COVER, 0);
        }

        const lv_opa_t fg_opa = sub.active ? LV_OPA_COVER : 148;
        const lv_opa_t track_opa = sub.active ? 72 : 48;

        if (dual_ring_) {
            // Outer 7d weekly ring (98x98 centered at 59, 67 -> pos 10, 18)
            lv_obj_t *arc_out = lv_arc_create(tile);
            lv_obj_set_size(arc_out, 98, 98);
            lv_obj_set_pos(arc_out, 10, 18);
            lv_arc_set_bg_angles(arc_out, 128, 52);
            lv_arc_set_range(arc_out, 0, 100);
            lv_obj_remove_style(arc_out, nullptr, LV_PART_KNOB);
            lv_obj_clear_flag(arc_out, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_arc_rounded(arc_out, true, LV_PART_MAIN);
            lv_obj_set_style_arc_rounded(arc_out, true, LV_PART_INDICATOR);

            if (sub.weekly.present) {
                lv_arc_set_value(arc_out, static_cast<int16_t>(sub.weekly.remaining_percent + 0.5f));
                lv_obj_set_style_arc_width(arc_out, 7, LV_PART_MAIN);
                lv_obj_set_style_arc_width(arc_out, 7, LV_PART_INDICATOR);
                lv_obj_set_style_arc_color(arc_out, lv_color_hex(0x6E967E), LV_PART_MAIN);
                lv_obj_set_style_arc_opa(arc_out, track_opa, LV_PART_MAIN);
                lv_obj_set_style_arc_color(arc_out, quota_color(sub.weekly.remaining_percent, sub.provider, false),
                                           LV_PART_INDICATOR);
                lv_obj_set_style_arc_opa(arc_out, fg_opa, LV_PART_INDICATOR);
            } else {
                lv_arc_set_value(arc_out, 0);
                lv_obj_set_style_arc_width(arc_out, 2, LV_PART_MAIN);
                lv_obj_set_style_arc_color(arc_out, lv_color_hex(0x4F705D), LV_PART_MAIN);
                lv_obj_set_style_arc_opa(arc_out, 55, LV_PART_MAIN);
                lv_obj_set_style_arc_opa(arc_out, 0, LV_PART_INDICATOR);
            }

            // Inner 5h rolling ring (74x74 centered at 59, 67 -> pos 22, 30)
            lv_obj_t *arc_in = lv_arc_create(tile);
            lv_obj_set_size(arc_in, 74, 74);
            lv_obj_set_pos(arc_in, 22, 30);
            lv_arc_set_bg_angles(arc_in, 128, 52);
            lv_arc_set_range(arc_in, 0, 100);
            lv_obj_remove_style(arc_in, nullptr, LV_PART_KNOB);
            lv_obj_clear_flag(arc_in, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_arc_rounded(arc_in, true, LV_PART_MAIN);
            lv_obj_set_style_arc_rounded(arc_in, true, LV_PART_INDICATOR);

            if (sub.five_hour.present) {
                lv_arc_set_value(arc_in, static_cast<int16_t>(sub.five_hour.remaining_percent + 0.5f));
                lv_obj_set_style_arc_width(arc_in, 6, LV_PART_MAIN);
                lv_obj_set_style_arc_width(arc_in, 6, LV_PART_INDICATOR);
                lv_obj_set_style_arc_color(arc_in, lv_color_hex(0x6E967E), LV_PART_MAIN);
                lv_obj_set_style_arc_opa(arc_in, track_opa, LV_PART_MAIN);
                lv_obj_set_style_arc_color(arc_in, quota_color(sub.five_hour.remaining_percent, sub.provider, true),
                                           LV_PART_INDICATOR);
                lv_obj_set_style_arc_opa(arc_in, fg_opa, LV_PART_INDICATOR);
            } else {
                lv_arc_set_value(arc_in, 0);
                lv_obj_set_style_arc_width(arc_in, 2, LV_PART_MAIN);
                lv_obj_set_style_arc_color(arc_in, lv_color_hex(0x4F705D), LV_PART_MAIN);
                lv_obj_set_style_arc_opa(arc_in, 55, LV_PART_MAIN);
                lv_obj_set_style_arc_opa(arc_in, 0, LV_PART_INDICATOR);
            }
        } else {
            // Single bottleneck ring
            float rem = 100.0f;
            if (sub.five_hour.present) rem = std::min(rem, sub.five_hour.remaining_percent);
            if (sub.weekly.present)    rem = std::min(rem, sub.weekly.remaining_percent);

            lv_obj_t *arc = lv_arc_create(tile);
            lv_obj_set_size(arc, 94, 94);
            lv_obj_set_pos(arc, 12, 20);
            lv_arc_set_bg_angles(arc, 128, 52);
            lv_arc_set_range(arc, 0, 100);
            lv_arc_set_value(arc, static_cast<int16_t>(rem + 0.5f));
            lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
            lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_arc_width(arc, 9, LV_PART_MAIN);
            lv_obj_set_style_arc_width(arc, 9, LV_PART_INDICATOR);
            lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
            lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(arc, lv_color_hex(0x6E967E), LV_PART_MAIN);
            lv_obj_set_style_arc_opa(arc, track_opa, LV_PART_MAIN);
            lv_obj_set_style_arc_color(arc, quota_color(rem, sub.provider, false), LV_PART_INDICATOR);
            lv_obj_set_style_arc_opa(arc, fg_opa, LV_PART_INDICATOR);
        }

        // Official 30x30 brand logo dead-center inside ring (59, 67 -> pos 44, 52)
        lv_obj_t *logo = lv_img_create(tile);
        lv_img_set_src(logo, provider_logo(sub.provider));
        lv_obj_set_pos(logo, 44, 52);
        lv_obj_set_style_img_opa(logo, fg_opa, 0);
        lv_obj_clear_flag(logo, LV_OBJ_FLAG_CLICKABLE);

        // Bottom 76° gap reset countdown (NO secondary labels!)
        const std::string cd = McpClient::format_countdown(sub.next_reset_epoch, now);
        const bool urgent =
            (sub.weekly.present && sub.weekly.remaining_percent <= 20.0f) ||
            (sub.five_hour.present && sub.five_hour.remaining_percent <= 20.0f);

        lv_obj_t *reset_lbl = lv_label_create(tile);
        lv_label_set_text(reset_lbl, cd.c_str());
        lv_obj_set_style_text_font(reset_lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(
            reset_lbl, urgent ? lv_color_hex(0xF0BD80) : lv_color_hex(0xEDFFF3), 0);
        lv_obj_set_style_text_opa(reset_lbl, fg_opa, 0);
        lv_obj_set_width(reset_lbl, 84);
        lv_obj_set_style_text_align(reset_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(reset_lbl, 17, 108);
        lv_obj_clear_flag(reset_lbl, LV_OBJ_FLAG_CLICKABLE);
        reset_labels_.push_back(reset_lbl);

        // Tap ring -> Detail View
        lv_obj_set_user_data(tile, reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
        lv_obj_add_event_cb(
            tile,
            [](lv_event_t *e) {
                auto *self = static_cast<PulseUI *>(lv_event_get_user_data(e));
                auto *target = lv_event_get_target(e);
                const auto idx = static_cast<std::size_t>(
                    reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target)));
                if (idx < self->subs_.size()) {
                    self->render_detail(idx);
                }
            },
            LV_EVENT_SHORT_CLICKED, this);
    }

    if (overflow) {
        // Minimal 3px Matrix-green scroll rail (no text)
        lv_obj_t *rail = make_clean_box(content_layer_, 72, 3);
        lv_obj_set_pos(rail, (W - 72) / 2, BODY_H - 6);
        lv_obj_set_style_radius(rail, 2, 0);
        lv_obj_set_style_bg_color(rail, lv_color_hex(0x164A2B), 0);
        lv_obj_set_style_bg_opa(rail, LV_OPA_COVER, 0);

        scroll_thumb_ = make_clean_box(rail, 28, 3);
        lv_obj_set_pos(scroll_thumb_, 0, 0);
        lv_obj_set_style_radius(scroll_thumb_, 2, 0);
        lv_obj_set_style_bg_color(scroll_thumb_, lv_color_hex(0x39FF7A), 0);
        lv_obj_set_style_bg_opa(scroll_thumb_, LV_OPA_COVER, 0);

        lv_obj_add_event_cb(
            carousel_,
            [](lv_event_t *e) {
                auto *self = static_cast<PulseUI *>(lv_event_get_user_data(e));
                self->update_scroll_thumb();
            },
            LV_EVENT_SCROLL, this);
        lv_obj_update_layout(carousel_);
        update_scroll_thumb();
    }
}

void PulseUI::update_scroll_thumb() {
    if (!carousel_ || !scroll_thumb_)
        return;
    const lv_coord_t sx = lv_obj_get_scroll_x(carousel_);
    const lv_coord_t right = lv_obj_get_scroll_right(carousel_);
    const lv_coord_t total_extra = sx + right;
    if (total_extra <= 0)
        return;
    const int thumb_w = std::max(18, (72 * W) / (W + total_extra));
    const int x = (sx * (72 - thumb_w)) / total_extra;
    lv_obj_set_width(scroll_thumb_, thumb_w);
    lv_obj_set_x(scroll_thumb_, std::clamp(x, 0, 72 - thumb_w));
}

void PulseUI::render_detail(std::size_t index) {
    if (index >= subs_.size())
        return;
    detail_index_ = index;
    mode_ = ScreenMode::detail;
    clear_content();

    const auto &sub = subs_[index];
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));

    lv_obj_t *panel = make_clean_box(content_layer_, W, BODY_H);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x020A06), 0);
    lv_obj_set_style_bg_opa(panel, 218, 0);

    // Left: Official brand logo + active ring badge
    lv_obj_t *logo_box = make_clean_box(panel, 96, 96);
    lv_obj_set_pos(logo_box, 22, 27);
    lv_obj_set_style_radius(logo_box, 16, 0);
    lv_obj_set_style_bg_color(logo_box, lv_color_hex(0x05180E), 0);
    lv_obj_set_style_bg_opa(logo_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(logo_box, sub.active ? 2 : 1, 0);
    lv_obj_set_style_border_color(
        logo_box, sub.active ? lv_color_hex(0x39FF7A) : lv_color_hex(0x214D33), 0);

    lv_obj_t *logo = lv_img_create(logo_box);
    lv_img_set_src(logo, provider_logo(sub.provider));
    lv_obj_center(logo);

    // Center: Provider + 5h & 7d progress bars
    lv_obj_t *title = lv_label_create(panel);
    std::string heading = provider_name(sub.provider);
    if (!sub.plan.empty()) heading += " · " + sub.plan;
    if (sub.active) heading += "  [ACTIVE]";
    lv_label_set_text(title, heading.c_str());
    lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xECFFF2), 0);
    lv_obj_set_pos(title, 138, 18);

    auto add_bar = [&](int y, const char *tag, const QuotaWindow &qw, bool is_inner) {
        char head[64];
        if (qw.present) {
            const std::string cd = McpClient::format_countdown(qw.reset_at_epoch, now);
            std::snprintf(head, sizeof(head), "%s  %d%% left   (%s)", tag,
                          static_cast<int>(qw.remaining_percent + 0.5f), cd.c_str());
        } else {
            std::snprintf(head, sizeof(head), "%s  --", tag);
        }
        lv_obj_t *lbl = lv_label_create(panel);
        lv_label_set_text(lbl, head);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(0xA6CCB4), 0);
        lv_obj_set_pos(lbl, 138, y);

        lv_obj_t *bar = lv_bar_create(panel);
        lv_obj_set_size(bar, 340, 8);
        lv_obj_set_pos(bar, 138, y + 18);
        lv_bar_set_range(bar, 0, 100);
        lv_bar_set_value(bar, qw.present ? static_cast<int32_t>(qw.remaining_percent + 0.5f) : 0,
                         LV_ANIM_OFF);
        lv_obj_set_style_radius(bar, 4, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 4, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0x133322), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, quota_color(qw.remaining_percent, sub.provider, is_inner),
                                  LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    };

    add_bar(52, "5H", sub.five_hour, true);
    add_bar(94, "7D", sub.weekly, false);

    // Right: Reset countdown + BACK button
    lv_obj_t *div = make_clean_box(panel, 1, 106);
    lv_obj_set_pos(div, 500, 22);
    lv_obj_set_style_bg_color(div, lv_color_hex(0x1E5433), 0);
    lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);

    lv_obj_t *cd_lbl = lv_label_create(panel);
    lv_label_set_text(cd_lbl, McpClient::format_countdown(sub.next_reset_epoch, now).c_str());
    lv_obj_set_style_text_font(cd_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(cd_lbl, lv_color_hex(0x39FF7A), 0);
    lv_obj_set_pos(cd_lbl, 518, 30);

    lv_obj_t *back_btn = make_clean_box(panel, 100, 34);
    lv_obj_set_pos(back_btn, 518, 86);
    lv_obj_set_style_radius(back_btn, 8, 0);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(0x0E2F1B), 0);
    lv_obj_set_style_bg_opa(back_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(back_btn, 1, 0);
    lv_obj_set_style_border_color(back_btn, lv_color_hex(0x39FF7A), 0);
    lv_obj_add_flag(back_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        back_btn,
        [](lv_event_t *e) {
            auto *self = static_cast<PulseUI *>(lv_event_get_user_data(e));
            self->render_dashboard();
        },
        LV_EVENT_CLICKED, this);

    lv_obj_t *btxt = lv_label_create(back_btn);
    lv_label_set_text(btxt, "BACK");
    lv_obj_set_style_text_font(btxt, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(btxt, lv_color_hex(0x7DFFAA), 0);
    lv_obj_center(btxt);
}

void PulseUI::refresh_countdowns() {
    if (mode_ != ScreenMode::dashboard)
        return;
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    const std::size_t n = std::min(reset_labels_.size(), subs_.size());
    for (std::size_t i = 0; i < n; ++i) {
        if (!reset_labels_[i]) continue;
        const std::string cd = McpClient::format_countdown(subs_[i].next_reset_epoch, now);
        lv_label_set_text(reset_labels_[i], cd.c_str());
    }
}

} // namespace okou
