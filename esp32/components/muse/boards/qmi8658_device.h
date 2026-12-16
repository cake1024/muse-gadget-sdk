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

/*
 * A QST QMI8658 on a board's I2C bus, exposed as the well-known devices accel
 * and gyro (components/capabilities_registry, components/muse_apps/sdk/api/api.json).
 */

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    i2c_master_bus_handle_t bus;
    /* Screen frame (x right, y up, z out of screen) in chip axes:
     * screen[i] = chip[axis[i]] * sign[i]. */
    uint8_t axis[3];
    int8_t sign[3];
} qmi8658_device_cfg_t;

bool qmi8658_device_register(const qmi8658_device_cfg_t *cfg);

#ifdef __cplusplus
}
#endif
