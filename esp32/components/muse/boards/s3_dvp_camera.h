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
#pragma once

#include <stdbool.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name;
    int max_width, max_height;
    gpio_num_t pwdn, reset, xclk;
    gpio_num_t siod, sioc;
    gpio_num_t d[8];
    gpio_num_t vsync, href, pclk;
    i2c_port_num_t sccb_i2c_port;
    ledc_timer_t ledc_timer;
    ledc_channel_t ledc_channel;
    bool hmirror;
    bool vflip;
} s3_dvp_camera_cfg_t;

/* Keeps PWDN high (asleep) at boot and registers the camera backend. */
void s3_dvp_camera_register(const s3_dvp_camera_cfg_t *cfg);

/* camera.capture: one JPEG, base64-encoded; *error says why on false. */
bool s3_dvp_camera_capture(char **jpeg_base64, const char **error);

#ifdef __cplusplus
}
#endif
