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
 * ESP32-S3 8-bit DVP camera capture (OV5640 / OV2640) through esp32-camera.
 *
 * Uses the sensor's built-in hardware JPEG output so the ESP32-S3 needs no
 * software JPEG encoder. The sensor stays powered down via PWDN (active high)
 * except while a capture runs, avoiding idle heat and battery drain.
 */
#include "s3_dvp_camera.h"
#include "camera.h"

#include <stdlib.h>
#include <string.h>

#include "esp_camera.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

/* Auto-exposure and white-balance settle time before keeping a JPEG frame. */
#define SETTLE_US      1000000
#define GRAB_LIMIT_US  (SETTLE_US + 3000000)
#define WAKE_MS        20
/* Keep the base64 payload comfortably inside Muse's command timeout. */
#define JPEG_MAX_BYTES (150 * 1024)

static const char *TAG = "s3.camera";
static s3_dvp_camera_cfg_t s_cfg;
static camera_driver_t s_driver;

static void pwdn_set(bool sleep)
{
    if (s_cfg.pwdn == GPIO_NUM_NC) {
        return;
    }
    gpio_set_level(s_cfg.pwdn, sleep ? 1 : 0);
}

static esp_err_t init(void)
{
    return ESP_OK;
}

static esp_err_t capture_once(framesize_t size, int quality, camera_frame_t *out)
{
    const camera_config_t cam_cfg = {
        .pin_pwdn = (int)s_cfg.pwdn,
        .pin_reset = (int)s_cfg.reset,
        .pin_xclk = (int)s_cfg.xclk,
        .pin_sccb_sda = (int)s_cfg.siod,
        .pin_sccb_scl = (int)s_cfg.sioc,
        .pin_d0 = (int)s_cfg.d[0],
        .pin_d1 = (int)s_cfg.d[1],
        .pin_d2 = (int)s_cfg.d[2],
        .pin_d3 = (int)s_cfg.d[3],
        .pin_d4 = (int)s_cfg.d[4],
        .pin_d5 = (int)s_cfg.d[5],
        .pin_d6 = (int)s_cfg.d[6],
        .pin_d7 = (int)s_cfg.d[7],
        .pin_vsync = (int)s_cfg.vsync,
        .pin_href = (int)s_cfg.href,
        .pin_pclk = (int)s_cfg.pclk,
        .xclk_freq_hz = 20000000,
        .ledc_timer = s_cfg.ledc_timer,
        .ledc_channel = s_cfg.ledc_channel,
        .pixel_format = PIXFORMAT_JPEG,
        .frame_size = size,
        .jpeg_quality = quality,
        .fb_count = 2,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
        .sccb_i2c_port = s_cfg.sccb_i2c_port,
    };

    pwdn_set(false);
    vTaskDelay(pdMS_TO_TICKS(WAKE_MS));

    esp_err_t err = esp_camera_init(&cam_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_camera_init failed: %s", esp_err_to_name(err));
        pwdn_set(true);
        return err == ESP_ERR_NOT_FOUND ? ESP_ERR_NOT_FOUND : err;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (s) {
        if (s_cfg.hmirror) {
            s->set_hmirror(s, 1);
        }
        if (s_cfg.vflip) {
            s->set_vflip(s, 1);
        }
    }

    int64_t start = esp_timer_get_time();
    int64_t until = start + SETTLE_US;
    uint8_t *jpeg = NULL;
    size_t len = 0;
    int width = 0, height = 0;
    int frames = 0;
    (void)frames;

    err = ESP_ERR_TIMEOUT;
    while (esp_timer_get_time() - start < GRAB_LIMIT_US) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        frames++;
        bool valid_jpeg = fb->format == PIXFORMAT_JPEG && fb->len >= 4 &&
                          fb->buf[0] == 0xFF && fb->buf[1] == 0xD8;
        int64_t now = esp_timer_get_time();
        if (valid_jpeg && now >= until) {
            if (fb->len > JPEG_MAX_BYTES) {
                ESP_LOGW(TAG, "frame %d too large (%u bytes, q=%d)",
                         frames, (unsigned)fb->len, quality);
                err = ESP_ERR_INVALID_SIZE;
            } else {
                jpeg = heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!jpeg) {
                    err = ESP_ERR_NO_MEM;
                } else {
                    memcpy(jpeg, fb->buf, fb->len);
                    len = fb->len;
                    width = (int)fb->width;
                    height = (int)fb->height;
                    err = ESP_OK;
                    ESP_LOGI(TAG, "kept frame %d: %dx%d JPEG %u bytes (q=%d)",
                             frames, width, height, (unsigned)len, quality);
                }
            }
            esp_camera_fb_return(fb);
            break;
        }
        esp_camera_fb_return(fb);
    }

    esp_camera_deinit();
    pwdn_set(true);

    if (err != ESP_OK) {
        free(jpeg);
        return err;
    }
    *out = (camera_frame_t){
        .jpeg = jpeg,
        .len = len,
        .width = width,
        .height = height,
        .priv = jpeg,
    };
    return ESP_OK;
}

static esp_err_t capture(camera_frame_t *out)
{
    /* Try 800x600 first; fall back to higher compression or 640x480 if >150 KB. */
    esp_err_t err = capture_once(FRAMESIZE_SVGA, 12, out);
    if (err == ESP_ERR_INVALID_SIZE) {
        err = capture_once(FRAMESIZE_SVGA, 24, out);
    }
    if (err == ESP_ERR_INVALID_SIZE) {
        err = capture_once(FRAMESIZE_VGA, 20, out);
    }
    return err;
}

static void release(camera_frame_t *frame)
{
    free(frame->priv);
}

void s3_dvp_camera_register(const s3_dvp_camera_cfg_t *cfg)
{
    s_cfg = *cfg;
    if (s_cfg.pwdn != GPIO_NUM_NC) {
        const gpio_config_t io = {
            .pin_bit_mask = 1ULL << s_cfg.pwdn,
            .mode = GPIO_MODE_OUTPUT,
        };
        gpio_config(&io);
        pwdn_set(true);
    }
    s_driver = (camera_driver_t){
        .name = s_cfg.name ? s_cfg.name : "ESP32-S3 DVP camera",
        .max_width = s_cfg.max_width > 0 ? s_cfg.max_width : 800,
        .max_height = s_cfg.max_height > 0 ? s_cfg.max_height : 600,
        .init = init,
        .capture = capture,
        .release = release,
    };
    camera_register(&s_driver);
}

bool s3_dvp_camera_capture(char **jpeg_base64, const char **error)
{
    *jpeg_base64 = NULL;
    camera_frame_t frame;
    esp_err_t err = camera_capture(&frame);
    if (err != ESP_OK) {
        *error = err == ESP_ERR_NO_MEM ? "camera memory allocation failed"
               : err == ESP_ERR_INVALID_STATE ? "camera busy"
               : err == ESP_ERR_NOT_FOUND ? "no camera sensor found"
               : err == ESP_ERR_TIMEOUT ? "camera sent no frame"
               : err == ESP_ERR_INVALID_SIZE ? "frame over 150 KB even at low quality"
                                             : "camera capture failed";
        return false;
    }
    size_t cap = (frame.len + 2) / 3 * 4 + 1;
    size_t len = 0;
    *jpeg_base64 = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (*jpeg_base64 && mbedtls_base64_encode((unsigned char *)*jpeg_base64, cap, &len,
                                              frame.jpeg, frame.len) != 0) {
        free(*jpeg_base64);
        *jpeg_base64 = NULL;
    }
    camera_release(&frame);
    if (!*jpeg_base64) {
        *error = "camera base64 allocation failed";
        return false;
    }
    return true;
}
