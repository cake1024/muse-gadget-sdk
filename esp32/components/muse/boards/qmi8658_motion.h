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
#include "driver/i2c_master.h"
#include "muse_motion_core.h"

esp_err_t muse_qmi8658_enable(i2c_master_bus_handle_t bus, bool enable);
esp_err_t muse_qmi8658_read(muse_motion_sample_t *out);

/* Shared helpers for capabilities_registry (qmi8658_device.c). */
esp_err_t muse_qmi8658_probe(i2c_master_bus_handle_t bus);
esp_err_t muse_qmi8658_app_set(i2c_master_bus_handle_t bus, bool accel_on, bool gyro_on);
esp_err_t muse_qmi8658_read_ag(float acc_g[3], float gyr_dps[3], bool read_gyro);
