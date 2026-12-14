#!/usr/bin/env python3
# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Waveshare ESP32-S3-Touch-LCD-2-C overlay invariants and s3_dvp_camera.c
lifecycle tests (PWDN sleep/wake, AE settle, size fallback, base64 output)."""

from __future__ import annotations

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARDS = ROOT / "components" / "muse" / "boards"
CAMERA = ROOT / "components" / "camera"
OVERLAY = ROOT / "devices" / "sdkconfig.muse-waveshare-s3-lcd2"

FAKES_H = r"""#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_TIMEOUT 0x107
static inline const char *esp_err_to_name(esp_err_t e) { (void)e; return "err"; }

typedef int gpio_num_t;
#define GPIO_NUM_NC (-1)
#define GPIO_MODE_OUTPUT 2
typedef struct { uint64_t pin_bit_mask; int mode; } gpio_config_t;
typedef int i2c_port_num_t;
typedef int ledc_timer_t;
typedef int ledc_channel_t;

typedef enum { PIXFORMAT_JPEG = 4 } pixformat_t;
typedef enum { FRAMESIZE_VGA = 8, FRAMESIZE_SVGA = 9 } framesize_t;
typedef enum { CAMERA_FB_IN_PSRAM = 0 } camera_fb_location_t;
typedef enum { CAMERA_GRAB_LATEST = 1 } camera_grab_mode_t;

typedef struct {
    int pin_pwdn, pin_reset, pin_xclk, pin_sccb_sda, pin_sccb_scl;
    int pin_d0, pin_d1, pin_d2, pin_d3, pin_d4, pin_d5, pin_d6, pin_d7;
    int pin_vsync, pin_href, pin_pclk;
    int xclk_freq_hz;
    ledc_timer_t ledc_timer;
    ledc_channel_t ledc_channel;
    pixformat_t pixel_format;
    framesize_t frame_size;
    int jpeg_quality;
    size_t fb_count;
    camera_fb_location_t fb_location;
    camera_grab_mode_t grab_mode;
    i2c_port_num_t sccb_i2c_port;
} camera_config_t;

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t width;
    size_t height;
    pixformat_t format;
} camera_fb_t;

typedef struct sensor_s {
    int (*set_hmirror)(struct sensor_s *s, int enable);
    int (*set_vflip)(struct sensor_s *s, int enable);
} sensor_t;

#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
static inline void *heap_caps_malloc(size_t n, int caps) { (void)caps; return malloc(n); }
#define ESP_LOGI(tag, fmt, ...) do { (void)(tag); (void)(fmt); } while (0)
#define ESP_LOGW(tag, fmt, ...) do { (void)(tag); (void)(fmt); } while (0)
#define pdMS_TO_TICKS(ms) (ms)
static inline void vTaskDelay(int t) { (void)t; }

extern int g_pwdn_level;
extern int g_init_calls;
extern int g_deinit_calls;
extern esp_err_t g_init_ret;
extern int64_t g_now_us;
extern size_t g_frame_len;
extern int g_hmirror_val;
extern int g_last_quality;
extern framesize_t g_last_size;

static inline esp_err_t gpio_config(const gpio_config_t *c) { (void)c; return ESP_OK; }
static inline esp_err_t gpio_set_level(gpio_num_t pin, uint32_t lvl) {
    (void)pin; g_pwdn_level = (int)lvl; return ESP_OK;
}
static inline int64_t esp_timer_get_time(void) { return g_now_us; }
esp_err_t esp_camera_init(const camera_config_t *cfg);
esp_err_t esp_camera_deinit(void);
sensor_t *esp_camera_sensor_get(void);
camera_fb_t *esp_camera_fb_get(void);
void esp_camera_fb_return(camera_fb_t *fb);
int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen,
                          const unsigned char *src, size_t slen);
"""

HARNESS_C = r"""#include "fakes.h"
#include "s3_dvp_camera.h"
#include <stdio.h>

int g_pwdn_level = -1;
int g_init_calls = 0;
int g_deinit_calls = 0;
esp_err_t g_init_ret = ESP_OK;
int64_t g_now_us = 0;
size_t g_frame_len = 16;
int g_hmirror_val = -1;
int g_last_quality = -1;
framesize_t g_last_size = FRAMESIZE_SVGA;
static int s_oversize_attempts = 0;
static bool s_this_oversize = false;
static uint8_t s_fake_buf[200 * 1024];
static camera_fb_t s_fb;

static int fake_hmirror(sensor_t *s, int en) { (void)s; g_hmirror_val = en; return 0; }
static int fake_vflip(sensor_t *s, int en) { (void)s; (void)en; return 0; }
static sensor_t s_sensor = { .set_hmirror = fake_hmirror, .set_vflip = fake_vflip };

esp_err_t esp_camera_init(const camera_config_t *cfg) {
    assert(g_pwdn_level == 0); /* must be awake before init */
    g_init_calls++;
    g_last_quality = cfg->jpeg_quality;
    g_last_size = cfg->frame_size;
    s_this_oversize = s_oversize_attempts > 0;
    if (s_oversize_attempts > 0) s_oversize_attempts--;
    return g_init_ret;
}

esp_err_t esp_camera_deinit(void) {
    g_deinit_calls++;
    return ESP_OK;
}

sensor_t *esp_camera_sensor_get(void) { return &s_sensor; }

camera_fb_t *esp_camera_fb_get(void) {
    g_now_us += 600000; /* two frames pass 1s settle */
    s_fake_buf[0] = 0xFF;
    s_fake_buf[1] = 0xD8;
    s_fake_buf[2] = 0xFF;
    s_fake_buf[3] = 0xE0;
    s_fb.buf = s_fake_buf;
    s_fb.len = s_this_oversize ? (160 * 1024) : g_frame_len;
    s_fb.width = g_last_size == FRAMESIZE_SVGA ? 800 : 640;
    s_fb.height = g_last_size == FRAMESIZE_SVGA ? 600 : 480;
    s_fb.format = PIXFORMAT_JPEG;
    return &s_fb;
}

void esp_camera_fb_return(camera_fb_t *fb) { (void)fb; }

int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen,
                          const unsigned char *src, size_t slen) {
    (void)src;
    if (dlen < 5) return -1;
    memcpy(dst, "JPEG", 5);
    *olen = 4;
    (void)slen;
    return 0;
}

int main(void) {
    const s3_dvp_camera_cfg_t cfg = {
        .name = "OV5640",
        .max_width = 800,
        .max_height = 600,
        .pwdn = 17,
        .reset = -1,
        .xclk = 8,
        .siod = 21,
        .sioc = 16,
        .d = {12, 13, 15, 11, 14, 10, 7, 2},
        .vsync = 6, .href = 4, .pclk = 9,
        .sccb_i2c_port = 1,
        .ledc_timer = 1,
        .ledc_channel = 1,
        .hmirror = true,
    };
    s3_dvp_camera_register(&cfg);
    assert(g_pwdn_level == 1); /* asleep at boot */

    /* Normal capture wakes, sets hmirror, deinits, and sleeps PWDN again. */
    char *b64 = NULL;
    const char *err = NULL;
    g_now_us = 0;
    assert(s3_dvp_camera_capture(&b64, &err));
    assert(b64 && strcmp(b64, "JPEG") == 0);
    assert(g_pwdn_level == 1);
    assert(g_init_calls == 1 && g_deinit_calls == 1);
    assert(g_hmirror_val == 1);
    free(b64);

    /* Oversized SVGA triggers fallback to q=24 and then VGA. */
    s_oversize_attempts = 2;
    g_now_us = 0;
    assert(s3_dvp_camera_capture(&b64, &err));
    assert(g_last_size == FRAMESIZE_VGA && g_last_quality == 20);
    assert(g_pwdn_level == 1);
    assert(g_init_calls == 4 && g_deinit_calls == 4);
    free(b64);

    /* Missing sensor still leaves PWDN high (asleep). */
    g_init_ret = ESP_ERR_NOT_FOUND;
    assert(!s3_dvp_camera_capture(&b64, &err));
    assert(err && strcmp(err, "no camera sensor found") == 0);
    assert(g_pwdn_level == 1);

    puts("ok");
    return 0;
}
"""

HEADERS = (
    "driver/gpio.h", "driver/i2c_master.h", "driver/ledc.h",
    "esp_camera.h", "esp_check.h", "esp_err.h", "esp_heap_caps.h",
    "esp_log.h", "esp_timer.h", "freertos/FreeRTOS.h", "freertos/task.h",
    "mbedtls/base64.h",
)


class WaveshareS3Lcd2Test(unittest.TestCase):
    def test_overlay_enables_camera_imu_latest_reply_and_disables_tunnel(self) -> None:
        text = OVERLAY.read_text()
        for line in (
            'CONFIG_IDF_TARGET="esp32s3"',
            'CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD2=y',
            'CONFIG_HOMEHUB_TUNNEL=n',
            'CONFIG_MUSE_S3_DVP_CAMERA=y',
            'CONFIG_MUSE_MOTION_GESTURES=y',
            'CONFIG_MUSE_LATEST_REPLY=y',
            'CONFIG_MUSE_AVATAR_SYNC=y',
            'CONFIG_MUSE_AVATAR_WHITE_MATTE=y',
            'CONFIG_MUSE_AVATAR_ANIMATIONS=y',
        ):
            self.assertIn(line, text)

    def test_s3_dvp_camera_lifecycle_and_fallback(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / "fakes.h").write_text(FAKES_H)
            for name in HEADERS:
                p = out / name
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text('#include "fakes.h"\n')
            harness = out / "harness.c"
            harness.write_text(HARNESS_C)
            binary = out / "s3_dvp_camera_harness"
            proc = subprocess.run(
                [*cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(out), "-I", str(BOARDS), "-I", str(CAMERA),
                 str(harness), str(BOARDS / "s3_dvp_camera.c"),
                 str(CAMERA / "camera.c"), "-o", str(binary)],
                text=True, capture_output=True,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            proc = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual((proc.returncode, proc.stdout), (0, b"ok\n"), proc.stderr.decode())


if __name__ == "__main__":
    unittest.main()
