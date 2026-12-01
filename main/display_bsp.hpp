// SPDX-License-Identifier: MIT
#pragma once

#include "lvgl.h"
#include "okou_types.hpp"
#include <cstdint>

namespace okou::bsp {

constexpr int LCD_LANDSCAPE_W = 640;
constexpr int LCD_LANDSCAPE_H = 172;

bool init(bool flip_180);
void poll_orientation();
void set_flip_180(bool flip);
void set_backlight(uint8_t percent);

bool lvgl_lock(int timeout_ms = -1);
void lvgl_unlock();

SystemStatus poll_system_status();
bool boot_button_pressed();
bool power_button_pressed();
bool release_power_latch();

} // namespace okou::bsp
