// SPDX-License-Identifier: MIT
// Waveshare ESP32-S3-Touch-LCD-3.49(B) V2 Hardware BSP:
//   - AXS15231B 172x640 QSPI IPS LCD (transposed to 640x172 landscape)
//   - AXS15231B I2C capacitive touch (SDA=17, SCL=18, addr=0x3B)
//   - TCA9554 I/O expander (SDA=47, SCL=48, addr=0x20: BL_EN, LCD_RST, SYS_EN)
//   - LEDC active-low backlight PWM on GPIO42
//   - Battery ADC on GPIO4 (ADC1_CH3, 1/3 divider)
#include "display_bsp.hpp"
#include "desk_orientation.hpp"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_heap_caps.h"
#include "esp_io_expander_tca9554.h"
#include "esp_lcd_axs15231b.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <ctime>

namespace okou::bsp {
namespace {

constexpr char TAG[] = "bsp_349";

// Hardware pins (Waveshare ESP32-S3-Touch-LCD-3.49 V2 / Rev1.1)
constexpr spi_host_device_t LCD_HOST = SPI3_HOST;
constexpr gpio_num_t PIN_SYS_SDA = GPIO_NUM_47;
constexpr gpio_num_t PIN_SYS_SCL = GPIO_NUM_48;
constexpr gpio_num_t PIN_TOUCH_SDA = GPIO_NUM_17;
constexpr gpio_num_t PIN_TOUCH_SCL = GPIO_NUM_18;
constexpr gpio_num_t PIN_LCD_CS = GPIO_NUM_9;
constexpr gpio_num_t PIN_LCD_PCLK = GPIO_NUM_10;
constexpr gpio_num_t PIN_LCD_D0 = GPIO_NUM_11;
constexpr gpio_num_t PIN_LCD_D1 = GPIO_NUM_12;
constexpr gpio_num_t PIN_LCD_D2 = GPIO_NUM_13;
constexpr gpio_num_t PIN_LCD_D3 = GPIO_NUM_14;
constexpr gpio_num_t PIN_BK_LIGHT = GPIO_NUM_42;
constexpr gpio_num_t PIN_PWR_BTN = GPIO_NUM_16; // Waveshare V2 SYS_OUT, active low
constexpr gpio_num_t PIN_BOOT_BTN = GPIO_NUM_0;
constexpr uint16_t TOUCH_I2C_ADDR = 0x3B;

constexpr uint32_t EXIO_TOUCH_INT = (1ULL << 0);
constexpr uint32_t EXIO_BL_EN = (1ULL << 1);
constexpr uint32_t EXIO_LCD_RST = (1ULL << 5);
constexpr uint32_t EXIO_SYS_EN = (1ULL << 6);
constexpr uint32_t EXIO_NS_MODE = (1ULL << 7);

constexpr int PHYS_W = 172;
constexpr int PHYS_H = 640;
constexpr int BAND_ROWS = 64; // 640 / 64 = 10 bands
constexpr int BAND_COUNT = PHYS_H / BAND_ROWS;
constexpr size_t DMA_BAND_PIXELS = PHYS_W * BAND_ROWS;
constexpr size_t DMA_BAND_BYTES = DMA_BAND_PIXELS * sizeof(uint16_t);

constexpr int LVGL_TICK_MS = 5;

const axs15231b_lcd_init_cmd_t kLcdInitCmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 100},
    {0x29, (uint8_t[]){0x00}, 0, 100},
};

i2c_master_bus_handle_t g_i2c_sys = nullptr;
i2c_master_bus_handle_t g_i2c_touch = nullptr;
i2c_master_dev_handle_t g_touch_dev = nullptr;
esp_io_expander_handle_t g_exio = nullptr;

esp_lcd_panel_handle_t g_panel = nullptr;
uint16_t *g_dma_buf[2] = {nullptr, nullptr};
SemaphoreHandle_t g_flush_sem = nullptr;
SemaphoreHandle_t g_lvgl_mux = nullptr;

adc_oneshot_unit_handle_t g_adc = nullptr;
adc_cali_handle_t g_adc_cali = nullptr;
bool g_adc_calibrated = false;

std::atomic_bool g_flip_180{false};
bool g_manual_flip = false;
bool g_gravity_flip = false;
i2c_master_dev_handle_t g_imu = nullptr;

void init_orientation_sensor() {
    // Waveshare V2 03_I2C_QMI8658: address 0x6B on the GPIO47/48 system bus.
    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = 0x6B;
    cfg.scl_speed_hz = 400000;
    if (i2c_master_bus_add_device(g_i2c_sys, &cfg, &g_imu) != ESP_OK) return;
    const uint8_t who_am_i = 0x00;
    uint8_t id = 0;
    const uint8_t setup[][2] = {
        {0x08, 0x00}, // CTRL7: disable sensors before configuring
        {0x02, 0x40}, // CTRL1: increment register address for burst reads
        {0x03, 0x08}, // CTRL2: +/-2 g, 31.25 Hz
        {0x08, 0x01}, // CTRL7: enable accelerometer only
    };
    bool ready = i2c_master_transmit_receive(g_imu, &who_am_i, 1, &id, 1, 20) == ESP_OK && id == 0x05;
    for (const auto &pair : setup) {
        if (!ready) break;
        ready = i2c_master_transmit(g_imu, pair, sizeof(pair), 20) == ESP_OK;
    }
    if (!ready) {
        i2c_master_bus_rm_device(g_imu);
        g_imu = nullptr;
        ESP_LOGW(TAG, "Gravity rotation unavailable; manual flip active");
    }
}

void apply_orientation_locked() {
    const bool flip = g_manual_flip != g_gravity_flip;
    if (g_flip_180.exchange(flip) != flip) lv_obj_invalidate(lv_scr_act());
}

bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t,
                                   esp_lcd_panel_io_event_data_t *, void *) {
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(g_flush_sem, &woken);
    return woken == pdTRUE;
}

void on_lvgl_tick(void *) {
    lv_tick_inc(LVGL_TICK_MS);
}

void lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *, lv_color_t *color_map) {
    const uint16_t *src = reinterpret_cast<const uint16_t *>(color_map);
    const bool flipped = g_flip_180.load(std::memory_order_relaxed);

    // Prime semaphore for the first transfer so we can pipeline CPU transpose + QSPI DMA.
    xSemaphoreGive(g_flush_sem);

    for (int band = 0; band < BAND_COUNT; ++band) {
        const int py0 = band * BAND_ROWS;
        uint16_t *dst = g_dma_buf[band & 1];

        // Transpose 640x172 landscape framebuffer into 172x64 physical band.
        if (!flipped) {
            for (int r = 0; r < BAND_ROWS; ++r) {
                const int lx = (PHYS_H - 1) - (py0 + r);
                uint16_t *row_out = dst + r * PHYS_W;
                const uint16_t *col_in = src + lx;
                for (int px = 0; px < PHYS_W; ++px) {
                    row_out[px] = col_in[px * LCD_LANDSCAPE_W];
                }
            }
        } else {
            for (int r = 0; r < BAND_ROWS; ++r) {
                const int lx = py0 + r;
                uint16_t *row_out = dst + r * PHYS_W;
                const uint16_t *col_in = src + lx;
                for (int px = 0; px < PHYS_W; ++px) {
                    const int ly = (PHYS_W - 1) - px;
                    row_out[px] = col_in[ly * LCD_LANDSCAPE_W];
                }
            }
        }

        // Wait for previous DMA strip before submitting this one.
        xSemaphoreTake(g_flush_sem, portMAX_DELAY);
        esp_lcd_panel_draw_bitmap(g_panel, 0, py0, PHYS_W, py0 + BAND_ROWS, dst);
    }

    // Wait for final strip transfer completion.
    xSemaphoreTake(g_flush_sem, portMAX_DELAY);
    lv_disp_flush_ready(drv);
}

void lvgl_touch_cb(lv_indev_drv_t *, lv_indev_data_t *data) {
    static uint8_t cmd[11] = {0xb5, 0xab, 0xa5, 0x5a, 0x0, 0x0, 0x0, 0x0e, 0x0, 0x0, 0x0};
    uint8_t buf[32] = {0};

    if (!g_touch_dev ||
        i2c_master_transmit_receive(g_touch_dev, cmd, sizeof(cmd), buf, sizeof(buf),
                                    pdMS_TO_TICKS(30)) != ESP_OK) {
        data->state = LV_INDEV_STATE_REL;
        return;
    }

    const uint8_t points = buf[1];
    if (points > 0 && points < 5) {
        int raw_x = ((static_cast<int>(buf[2] & 0x0F) << 8) | static_cast<int>(buf[3]));
        int raw_y = ((static_cast<int>(buf[4] & 0x0F) << 8) | static_cast<int>(buf[5]));
        raw_x = std::clamp(raw_x, 0, LCD_LANDSCAPE_W - 1);
        raw_y = std::clamp(raw_y, 0, LCD_LANDSCAPE_H - 1);
        if (g_flip_180.load(std::memory_order_relaxed)) {
            data->point.x = static_cast<lv_coord_t>((LCD_LANDSCAPE_W - 1) - raw_x);
            data->point.y = static_cast<lv_coord_t>((LCD_LANDSCAPE_H - 1) - raw_y);
        } else {
            data->point.x = static_cast<lv_coord_t>(raw_x);
            data->point.y = static_cast<lv_coord_t>(raw_y);
        }
        data->state = LV_INDEV_STATE_PR;
    } else {
        data->state = LV_INDEV_STATE_REL;
    }
}

void lvgl_task(void *) {
    for (;;) {
        uint32_t delay_ms = 20;
        if (lvgl_lock(100)) {
            delay_ms = lv_timer_handler();
            lvgl_unlock();
        }
        delay_ms = std::clamp<uint32_t>(delay_ms, 5, 50);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

void init_i2c_and_exio() {
    i2c_master_bus_config_t bus0 = {};
    bus0.clk_source = I2C_CLK_SRC_DEFAULT;
    bus0.i2c_port = I2C_NUM_0;
    bus0.scl_io_num = PIN_SYS_SCL;
    bus0.sda_io_num = PIN_SYS_SDA;
    bus0.glitch_ignore_cnt = 7;
    bus0.flags.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus0, &g_i2c_sys));

    i2c_master_bus_config_t bus1 = {};
    bus1.clk_source = I2C_CLK_SRC_DEFAULT;
    bus1.i2c_port = I2C_NUM_1;
    bus1.scl_io_num = PIN_TOUCH_SCL;
    bus1.sda_io_num = PIN_TOUCH_SDA;
    bus1.glitch_ignore_cnt = 7;
    bus1.flags.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus1, &g_i2c_touch));

    i2c_device_config_t touch_cfg = {};
    touch_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    touch_cfg.device_address = TOUCH_I2C_ADDR;
    touch_cfg.scl_speed_hz = 300000;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(g_i2c_touch, &touch_cfg, &g_touch_dev));

    esp_err_t err = esp_io_expander_new_i2c_tca9554(
        g_i2c_sys, ESP_IO_EXPANDER_I2C_TCA9554_ADDRESS_000, &g_exio);
    if (err == ESP_OK && g_exio) {
        esp_io_expander_set_dir(g_exio, EXIO_TOUCH_INT, IO_EXPANDER_INPUT);
        esp_io_expander_set_dir(g_exio, EXIO_BL_EN | EXIO_LCD_RST | EXIO_SYS_EN | EXIO_NS_MODE,
                                IO_EXPANDER_OUTPUT);
        // Latch battery power rail (SYS_EN) so unplugging USB keeps Case B running!
        esp_io_expander_set_level(g_exio, EXIO_SYS_EN | EXIO_NS_MODE, 1);
        esp_io_expander_set_level(g_exio, EXIO_BL_EN, 0);
        esp_io_expander_set_level(g_exio, EXIO_LCD_RST, 1);
    } else {
        ESP_LOGW(TAG, "TCA9554 init returned %s", esp_err_to_name(err));
    }
}

void init_backlight_pwm() {
    ledc_timer_config_t tcfg = {};
    tcfg.speed_mode = LEDC_LOW_SPEED_MODE;
    tcfg.duty_resolution = LEDC_TIMER_8_BIT;
    tcfg.timer_num = LEDC_TIMER_3;
    tcfg.freq_hz = 50 * 1000;
    tcfg.clk_cfg = LEDC_AUTO_CLK;
    ESP_ERROR_CHECK_WITHOUT_ABORT(ledc_timer_config(&tcfg));

    ledc_channel_config_t ccfg = {};
    ccfg.gpio_num = PIN_BK_LIGHT;
    ccfg.speed_mode = LEDC_LOW_SPEED_MODE;
    ccfg.channel = LEDC_CHANNEL_1;
    ccfg.intr_type = LEDC_INTR_DISABLE;
    ccfg.timer_sel = LEDC_TIMER_3;
    ccfg.duty = 255; // Active-LOW: 255 = off initially
    ccfg.hpoint = 0;
    ESP_ERROR_CHECK_WITHOUT_ABORT(ledc_channel_config(&ccfg));
}

void init_adc_and_button() {
    adc_oneshot_unit_init_cfg_t ucfg = {};
    ucfg.unit_id = ADC_UNIT_1;
    if (adc_oneshot_new_unit(&ucfg, &g_adc) == ESP_OK) {
        adc_oneshot_chan_cfg_t ccfg = {};
        ccfg.atten = ADC_ATTEN_DB_12;
        ccfg.bitwidth = ADC_BITWIDTH_12;
        adc_oneshot_config_channel(g_adc, ADC_CHANNEL_3, &ccfg);

        adc_cali_curve_fitting_config_t cal = {};
        cal.unit_id = ADC_UNIT_1;
        cal.atten = ADC_ATTEN_DB_12;
        cal.bitwidth = ADC_BITWIDTH_12;
        if (adc_cali_create_scheme_curve_fitting(&cal, &g_adc_cali) == ESP_OK) {
            g_adc_calibrated = true;
        }
    }

    gpio_config_t btn = {};
    btn.pin_bit_mask = (1ULL << PIN_BOOT_BTN) | (1ULL << PIN_PWR_BTN);
    btn.mode = GPIO_MODE_INPUT;
    btn.pull_up_en = GPIO_PULLUP_ENABLE;
    btn.pull_down_en = GPIO_PULLDOWN_DISABLE;
    btn.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&btn);
}

int lipo_voltage_to_percent(float v) {
    if (v <= 3.30f) return 0;
    if (v >= 4.18f) return 100;
    // Piecewise LiPo discharge curve (3.30V .. 4.18V)
    struct Pt { float v; int p; };
    static constexpr Pt kCurve[] = {
        {3.30f, 0}, {3.55f, 10}, {3.68f, 20}, {3.75f, 35},
        {3.82f, 50}, {3.90f, 65}, {4.00f, 80}, {4.10f, 92}, {4.18f, 100}
    };
    for (size_t i = 1; i < sizeof(kCurve) / sizeof(kCurve[0]); ++i) {
        if (v <= kCurve[i].v) {
            const float t = (v - kCurve[i - 1].v) / (kCurve[i].v - kCurve[i - 1].v);
            return static_cast<int>(kCurve[i - 1].p + t * (kCurve[i].p - kCurve[i - 1].p) + 0.5f);
        }
    }
    return 100;
}

} // namespace

bool init(bool flip_180) {
    g_manual_flip = flip_180;
    g_flip_180.store(flip_180, std::memory_order_relaxed);
    g_flush_sem = xSemaphoreCreateBinary();
    g_lvgl_mux = xSemaphoreCreateRecursiveMutex();

    init_backlight_pwm();
    init_i2c_and_exio();
    init_orientation_sensor();
    init_adc_and_button();

    spi_bus_config_t buscfg = {};
    buscfg.data0_io_num = PIN_LCD_D0;
    buscfg.data1_io_num = PIN_LCD_D1;
    buscfg.sclk_io_num = PIN_LCD_PCLK;
    buscfg.data2_io_num = PIN_LCD_D2;
    buscfg.data3_io_num = PIN_LCD_D3;
    buscfg.max_transfer_sz = DMA_BAND_BYTES;
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t panel_io = nullptr;
    esp_lcd_panel_io_spi_config_t io_cfg = {};
    io_cfg.cs_gpio_num = PIN_LCD_CS;
    io_cfg.dc_gpio_num = -1;
    io_cfg.spi_mode = 3;
    io_cfg.pclk_hz = 40 * 1000 * 1000;
    io_cfg.trans_queue_depth = 10;
    io_cfg.on_color_trans_done = on_color_trans_done;
    io_cfg.lcd_cmd_bits = 32;
    io_cfg.lcd_param_bits = 8;
    io_cfg.flags.quad_mode = true;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &panel_io));

    axs15231b_vendor_config_t vendor_cfg = {};
    vendor_cfg.flags.use_qspi_interface = 1;
    vendor_cfg.init_cmds = kLcdInitCmds;
    vendor_cfg.init_cmds_size = sizeof(kLcdInitCmds) / sizeof(kLcdInitCmds[0]);

    esp_lcd_panel_dev_config_t panel_cfg = {};
    panel_cfg.reset_gpio_num = -1;
    panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_cfg.bits_per_pixel = 16;
    panel_cfg.vendor_config = &vendor_cfg;
    ESP_ERROR_CHECK(esp_lcd_new_panel_axs15231b(panel_io, &panel_cfg, &g_panel));

    // Hardware reset via TCA9554 EXIO_LCD_RST
    if (g_exio) {
        esp_io_expander_set_level(g_exio, EXIO_LCD_RST, 1);
        vTaskDelay(pdMS_TO_TICKS(30));
        esp_io_expander_set_level(g_exio, EXIO_LCD_RST, 0);
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_io_expander_set_level(g_exio, EXIO_LCD_RST, 1);
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    ESP_ERROR_CHECK(esp_lcd_panel_init(g_panel));

    lv_init();

    g_dma_buf[0] = static_cast<uint16_t *>(heap_caps_malloc(DMA_BAND_BYTES, MALLOC_CAP_DMA));
    g_dma_buf[1] = static_cast<uint16_t *>(heap_caps_malloc(DMA_BAND_BYTES, MALLOC_CAP_DMA));
    auto *fb = static_cast<lv_color_t *>(
        heap_caps_malloc(LCD_LANDSCAPE_W * LCD_LANDSCAPE_H * sizeof(lv_color_t), MALLOC_CAP_SPIRAM));
    if (!g_dma_buf[0] || !g_dma_buf[1] || !fb) {
        ESP_LOGE(TAG, "Framebuffer allocation failed");
        return false;
    }

    static lv_disp_draw_buf_t disp_buf;
    lv_disp_draw_buf_init(&disp_buf, fb, nullptr, LCD_LANDSCAPE_W * LCD_LANDSCAPE_H);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = LCD_LANDSCAPE_W;
    disp_drv.ver_res = LCD_LANDSCAPE_H;
    disp_drv.flush_cb = lvgl_flush_cb;
    disp_drv.draw_buf = &disp_buf;
    disp_drv.full_refresh = 1;
    lv_disp_drv_register(&disp_drv);

    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = lvgl_touch_cb;
    lv_indev_drv_register(&indev_drv);

    esp_timer_create_args_t tick_args = {};
    tick_args.callback = &on_lvgl_tick;
    tick_args.name = "lvgl_tick";
    esp_timer_handle_t tick_timer = nullptr;
    ESP_ERROR_CHECK(esp_timer_create(&tick_args, &tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, LVGL_TICK_MS * 1000));

    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 8192, nullptr, 5, nullptr, 1);

    ESP_LOGI(TAG, "Display 640x172 landscape + AXS15231B touch initialized");
    return true;
}

void set_flip_180(bool flip) {
    if (lvgl_lock(-1)) {
        g_manual_flip = flip;
        apply_orientation_locked();
        lvgl_unlock();
    }
}

void poll_orientation() {
    if (!g_imu) return;
    static DeskOrientation orientation;
    const uint8_t first_axis = 0x35; // AX_L through AZ_H
    uint8_t raw[6];
    if (i2c_master_transmit_receive(g_imu, &first_axis, 1, raw, sizeof(raw), 15) != ESP_OK) {
        orientation.interrupt();
        return;
    }
    const auto axis = [&raw](int offset) {
        return static_cast<int16_t>(raw[offset] | (raw[offset + 1] << 8));
    };
    if (orientation.sample(axis(0), axis(2), axis(4)) && lvgl_lock(-1)) {
        g_gravity_flip = orientation.flipped();
        apply_orientation_locked();
        lvgl_unlock();
    }
}

void set_backlight(uint8_t percent) {
    const uint8_t clamped = std::min<uint8_t>(100, percent);
    if (g_exio) {
        esp_io_expander_set_level(g_exio, EXIO_BL_EN, clamped > 0 ? 1 : 0);
    }
    // Active-LOW PWM on Waveshare 3.49 V2: duty 0 = max brightness, 255 = off
    const uint32_t duty = 255U - (static_cast<uint32_t>(clamped) * 255U / 100U);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
}

bool lvgl_lock(int timeout_ms) {
    if (!g_lvgl_mux)
        return false;
    const TickType_t ticks = (timeout_ms < 0) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(g_lvgl_mux, ticks) == pdTRUE;
}

void lvgl_unlock() {
    if (g_lvgl_mux)
        xSemaphoreGiveRecursive(g_lvgl_mux);
}

SystemStatus poll_system_status() {
    SystemStatus st;

    wifi_ap_record_t ap = {};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        st.wifi_connected = true;
        st.wifi_rssi = ap.rssi;
    }

    if (g_adc) {
        int raw = 0;
        if (adc_oneshot_read(g_adc, ADC_CHANNEL_3, &raw) == ESP_OK) {
            float v = 0.0f;
            if (g_adc_calibrated) {
                int mv = 0;
                if (adc_cali_raw_to_voltage(g_adc_cali, raw, &mv) == ESP_OK) {
                    v = static_cast<float>(mv) * 0.003f;
                }
            } else {
                v = (static_cast<float>(raw) * 3.3f / 4096.0f) * 3.0f;
            }
            st.battery_voltage = v;
            st.battery_percent = lipo_voltage_to_percent(v);
            st.charging = (v >= 4.19f);
        }
    }

    const std::time_t now = std::time(nullptr);
    st.time_synced = (now > 1700000000LL);
    return st;
}

bool power_button_pressed() {
    return gpio_get_level(PIN_PWR_BTN) == 0;
}

bool release_power_latch() {
    return g_exio && esp_io_expander_set_level(g_exio, EXIO_SYS_EN, 0) == ESP_OK;
}

bool boot_button_pressed() {
    return gpio_get_level(PIN_BOOT_BTN) == 0;
}

} // namespace okou::bsp
