/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Waveshare ESP32-S3-Touch-LCD-2-C: ESP32-S3R8 (8 MB octal PSRAM), 16 MB
 * flash (W25Q128JVSI), 2" 240x320 IPS ST7789T3 SPI LCD, CST816D capacitive
 * touch, QMI8658C 6-axis IMU (0x6B), OV5640 5 MP DVP camera, battery voltage
 * divider on GPIO5 (200K/100K, 3:1), BOOT on GPIO0, native USB Serial/JTAG
 * (303a:1001). No onboard microphone or speaker: this is a visual/touch
 * interactive gadget with camera vision and IMU motion gestures.
 *
 * Sources:
 * - Official schematic: https://files.waveshare.com/wiki/ESP32-S3-Touch-LCD-2/ESP32-S3-Touch-LCD-2-SchDoc.pdf
 * - Official ESP-IDF demos: https://files.waveshare.com/wiki/ESP32-S3-Touch-LCD-2/ESP32-S3-Touch-LCD-2-Demo.zip
 *   (02_lvgl_qmi8658, 04_lvgl_battery, 05_lvgl_camera)
 * - Wiki: https://www.waveshare.com/wiki/ESP32-S3-Touch-LCD-2
 */
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "muse_board.h"
#include "muse_link.h"
#include "muse_lvgl_hold.h"
#include "muse_mem.h"
#if CONFIG_MUSE_MOTION_GESTURES
#include "qmi8658_motion.h"
#endif
#if CONFIG_MUSE_S3_DVP_CAMERA
#include "s3_dvp_camera.h"
#endif

static const char *TAG = "board";

#define LCD_H_RES 240
#define LCD_V_RES 320
#define LCD_HOST SPI2_HOST
#define LCD_MOSI GPIO_NUM_38
#define LCD_SCLK GPIO_NUM_39
#define LCD_MISO GPIO_NUM_40
#define LCD_DC GPIO_NUM_42
#define LCD_CS GPIO_NUM_45
#define LCD_RST GPIO_NUM_NC     /* tied to 3V3 via R14 10K (R16 NC) */
#define LCD_BL GPIO_NUM_1       /* active high via SS8050 NPN */
#define LCD_PCLK_HZ (40 * 1000 * 1000)
/* 12 lines x 240 px x 2 B x 2 buffers = 11.5 KB internal DMA RAM, leaving
 * >55 KB internal DMA headroom for Wi-Fi, TLS, H.264 avatar decode, and DVP camera. */
#define DRAW_BUF_LINES 12

/* Backlight PWM uses LEDC timer 0 / channel 0; camera XCLK uses timer 1 / channel 1. */
#define BL_LEDC_MODE LEDC_LOW_SPEED_MODE
#define BL_LEDC_TIMER LEDC_TIMER_0
#define BL_LEDC_CHANNEL LEDC_CHANNEL_0

#define I2C_SDA GPIO_NUM_48     /* shared by CST816D (0x15) and QMI8658C (0x6B) */
#define I2C_SCL GPIO_NUM_47
#define BOOT_GPIO GPIO_NUM_0    /* active low; RTC-capable, wakes deep sleep */
#define BATT_ADC ADC_CHANNEL_4  /* GPIO5, 200K/100K 3:1 voltage divider */

static i2c_master_bus_handle_t s_i2c;
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_touch_handle_t s_tp;
static lv_indev_t *s_touch_indev;
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static muse_gpio_button_t s_boot;

#if CONFIG_MUSE_MOTION_GESTURES
static esp_err_t motion_enable(bool enable)
{
    return muse_qmi8658_enable(s_i2c, enable);
}
#endif

static esp_err_t init(void)
{
    const i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_cfg, &s_i2c), TAG, "i2c");

    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_boot, BOOT_GPIO), TAG, "boot button");

    const adc_oneshot_unit_init_cfg_t adc_cfg = { .unit_id = ADC_UNIT_1 };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&adc_cfg, &s_adc), TAG, "adc");
    const adc_oneshot_chan_cfg_t ch_cfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12 };
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, BATT_ADC, &ch_cfg), TAG, "adc channel");
    const adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = ADC_UNIT_1,
        .chan = BATT_ADC,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali) != ESP_OK) {
        ESP_LOGW(TAG, "adc calibration unavailable; battery mV is uncalibrated");
    }

#if CONFIG_MUSE_S3_DVP_CAMERA
    /* Camera uses dedicated I2C1 (SDA 21, SCL 16) and LEDC timer 1 / ch 1.
     * PWDN (GPIO17) is held high at boot so the OV5640 sleeps until capture. */
    static const s3_dvp_camera_cfg_t cam_cfg = {
        .name = "OV5640 (Waveshare ESP32-S3-Touch-LCD-2-C)",
        .max_width = 800,
        .max_height = 600,
        .pwdn = GPIO_NUM_17,
        .reset = GPIO_NUM_NC,
        .xclk = GPIO_NUM_8,
        .siod = GPIO_NUM_21,
        .sioc = GPIO_NUM_16,
        .d = {
            GPIO_NUM_12, GPIO_NUM_13, GPIO_NUM_15, GPIO_NUM_11,
            GPIO_NUM_14, GPIO_NUM_10, GPIO_NUM_7,  GPIO_NUM_2,
        },
        .vsync = GPIO_NUM_6,
        .href = GPIO_NUM_4,
        .pclk = GPIO_NUM_9,
        .sccb_i2c_port = I2C_NUM_1,
        .ledc_timer = LEDC_TIMER_1,
        .ledc_channel = LEDC_CHANNEL_1,
        .hmirror = true,
        .vflip = false,
    };
    s3_dvp_camera_register(&cam_cfg);
#endif

    return ESP_OK;
}

static lv_display_t *display_start(lv_indev_t **touch)
{
    const ledc_timer_config_t bl_timer = {
        .speed_mode = BL_LEDC_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = BL_LEDC_TIMER,
        .freq_hz = 10000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t bl_ch = {
        .gpio_num = LCD_BL,
        .speed_mode = BL_LEDC_MODE,
        .channel = BL_LEDC_CHANNEL,
        .timer_sel = BL_LEDC_TIMER,
        .duty = 0,
    };
    if (ledc_timer_config(&bl_timer) != ESP_OK || ledc_channel_config(&bl_ch) != ESP_OK) {
        ESP_LOGE(TAG, "backlight pwm");
        return NULL;
    }

    const spi_bus_config_t bus = {
        .sclk_io_num = LCD_SCLK,
        .mosi_io_num = LCD_MOSI,
        .miso_io_num = LCD_MISO,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = LCD_H_RES * DRAW_BUF_LINES * 2,
    };
    if (spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
        ESP_LOGE(TAG, "spi bus");
        return NULL;
    }

    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = LCD_CS,
        .dc_gpio_num = LCD_DC,
        .spi_mode = 0,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    if (esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &s_io) != ESP_OK) {
        ESP_LOGE(TAG, "panel io");
        return NULL;
    }

    /* Official Waveshare 02_lvgl_qmi8658 demo: RGB order, invert_color(true),
     * portrait 240x320 with mirror(false, false) and swap_xy(false). */
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    if (esp_lcd_new_panel_st7789(s_io, &panel_cfg, &s_panel) != ESP_OK) {
        ESP_LOGE(TAG, "st7789");
        return NULL;
    }
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_mirror(s_panel, false, false);
    esp_lcd_panel_swap_xy(s_panel, false);
    esp_lcd_panel_invert_color(s_panel, true);
    esp_lcd_panel_disp_on_off(s_panel, true);

    esp_lv_adapter_config_t adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_cfg.task_core_id = MUSE_UI_CORE;
    adapter_cfg.task_priority = MUSE_UI_PRIORITY;
    if (esp_lv_adapter_init(&adapter_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "lvgl adapter");
        return NULL;
    }
    const esp_lv_adapter_display_config_t disp_cfg = {
        .panel = s_panel,
        .panel_io = s_io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = ESP_LV_ADAPTER_ROTATE_0,
            .hor_res = LCD_H_RES,
            .ver_res = LCD_V_RES,
            .buffer_height = DRAW_BUF_LINES,
            .use_psram = false,
            .require_double_buffer = true,
        },
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
    };
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
    if (!disp || esp_lv_adapter_start() != ESP_OK) {
        ESP_LOGE(TAG, "lvgl display");
        return NULL;
    }

    /* CST816D at 0x15 on shared I2C0. Polled (int_gpio_num = NC), matching
     * Waveshare's ESP-IDF demo and avoiding GPIO46 strapping quirks. */
    esp_lcd_panel_io_i2c_config_t tp_io_cfg = ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG();
    tp_io_cfg.scl_speed_hz = 400000;
    esp_lcd_panel_io_handle_t tp_io = NULL;
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = LCD_H_RES,
        .y_max = LCD_V_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    if (esp_lcd_new_panel_io_i2c(s_i2c, &tp_io_cfg, &tp_io) == ESP_OK &&
        esp_lcd_touch_new_i2c_cst816s(tp_io, &tp_cfg, &s_tp) == ESP_OK) {
        const esp_lv_adapter_touch_config_t lv_tp_cfg =
            ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, s_tp);
        *touch = s_touch_indev = esp_lv_adapter_register_touch(&lv_tp_cfg);
        ESP_LOGI(TAG, "touch: CST816D at 0x15 on I2C0 (%d/%d)", I2C_SDA, I2C_SCL);
    } else {
        ESP_LOGW(TAG, "touch init failed; running without touch");
    }

    return disp;
}

static bool display_lock(int timeout_ms)
{
    return esp_lv_adapter_lock(timeout_ms) == ESP_OK;
}

static void set_brightness(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL, pct * 1023 / 100);
    ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL);
}

static void panel_sleep(bool sleep)
{
    esp_lcd_panel_disp_sleep(s_panel, sleep);
}

static void display_pause(bool pause)
{
    muse_lvgl_hold(MUSE_LVGL_HOLD_SCREEN, pause);
}

/*
 * There is no microphone on this board. Either the BOOT button (GPIO0) or a
 * screen tap while pairing confirmation is waiting confirms pairing; BOOT also
 * wakes the screen and handles the 5 s hold in SAFE mode.
 */
static unsigned poll_buttons(void)
{
    unsigned ev = muse_gpio_button_poll(&s_boot);

    static bool touch_down;
    static bool touch_confirming;
    bool pressed = s_touch_indev &&
                   lv_indev_get_state(s_touch_indev) == LV_INDEV_STATE_PRESSED;
    if (pressed && !touch_down && muse_link_state() == MUSE_LINK_CONFIRM) {
        touch_confirming = true;
        ev |= MUSE_BTN_TALK_PRESS;
    } else if (!pressed && touch_down && touch_confirming) {
        touch_confirming = false;
        ev |= MUSE_BTN_TALK_RELEASE;
    }
    touch_down = pressed;
    return ev;
}

static bool safe_key(void)
{
    return muse_gpio_safe_key(BOOT_GPIO, true);
}

/* GPIO5 (ADC1_CH4) sees VBAT through R19=200K / R20=100K (3:1 divider). */
static esp_err_t read_power(muse_power_t *out)
{
    int sum = 0;
    for (int i = 0; i < 8; i++) {
        int v = 0;
        ESP_RETURN_ON_ERROR(adc_oneshot_read(s_adc, BATT_ADC, &v), TAG, "adc read");
        sum += v;
    }
    int raw = sum / 8;
    int mv = 0;
    if (s_cali) {
        ESP_RETURN_ON_ERROR(adc_cali_raw_to_voltage(s_cali, raw, &mv), TAG, "adc cali");
    } else {
        mv = raw * 3300 / 4096;
    }
    out->battery_mv = mv * 3;
    /* Without a dedicated VBUS or charger-STAT GPIO wired to the S3, USB power
     * holds the divider near 4.2 V. Keep percentage unset so battery sleep
     * policy doesn't misread USB as a cell; battery_mv stays for diagnostics. */
    out->battery_pct = -1;
    out->charging = false;
    out->usb = false;
    return ESP_OK;
}

static esp_err_t power_off(void)
{
    set_brightness(0);
    esp_lcd_panel_disp_on_off(s_panel, false);
    panel_sleep(true);
    /* No software power latch; deep sleep wakes on BOOT (GPIO0, RTC-capable).
     * Touch INT (GPIO46) is not an RTC GPIO on ESP32-S3. */
    ESP_RETURN_ON_ERROR(esp_sleep_enable_ext0_wakeup(BOOT_GPIO, 0), TAG, "boot wake");
    esp_deep_sleep_start();
    return ESP_FAIL;
}

static void safe_display_off(void)
{
    muse_board_pin_hold(LCD_BL, 0);
}

static const muse_board_t s_board = {
    .name = "Waveshare ESP32-S3-Touch-LCD-2-C",
    .width = LCD_H_RES,
    .height = LCD_V_RES,
    .round = false,
    .no_ring = true,
    .touch = true,
    .diagonal_in = 2.0f,
    .talk_button = "BOOT",
    .wake_button = "BOOT",
    .frame_ms = 40,
    .init = init,
    .display_start = display_start,
    .display_lock = display_lock,
    .display_unlock = esp_lv_adapter_unlock,
    .set_brightness = set_brightness,
    .safe_key = safe_key,
    .safe_display_off = safe_display_off,
    .panel_sleep = panel_sleep,
    .display_pause = display_pause,
    .poll_buttons = poll_buttons,
    .read_power = read_power,
#if CONFIG_MUSE_MOTION_GESTURES
    .motion_enable = motion_enable,
    .motion_read = muse_qmi8658_read,
#endif
    .power_off = power_off,
};

const muse_board_t *muse_board_get(void)
{
    return &s_board;
}
