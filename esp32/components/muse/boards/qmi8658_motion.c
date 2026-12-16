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

/* Register programming checked against Waveshare's 1.75C SensorLib examples:
 * https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.75C
 * 0x6b, WHO_AM_I=5, little-endian auto increment. Coordinates access between
 * muse_motion (21 Hz +/-2 g low-power) and Wasm app IMU streaming (125 Hz
 * +/-8 g accel and +/-2048 deg/s gyro) over the BSP's shared I2C bus. */
#include "qmi8658_motion.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define QMI8658_ADDR         0x6b
#define QMI8658_WHO_AM_I     0x05
#define QMI8658_REG_WHOAMI   0x00
#define QMI8658_REG_CTRL1    0x02
#define QMI8658_REG_CTRL2    0x03
#define QMI8658_REG_CTRL3    0x04
#define QMI8658_REG_CTRL7    0x08
#define QMI8658_REG_STATUS0  0x2e
#define QMI8658_REG_AX_L     0x35
#define QMI8658_REG_RST_RES  0x4d
#define QMI8658_REG_RESET    0x60

#define QMI8658_CTRL2_LP_2G_21HZ    0x0d   /* +/-2 g (16384 LSB/g), 21 Hz LP */
#define QMI8658_CTRL2_8G_125HZ      0x26   /* +/-8 g (4096 LSB/g), 125 Hz */
#define QMI8658_CTRL3_2048DPS_125HZ 0x76   /* +/-2048 deg/s (16 LSB/dps), 125 Hz */

static i2c_master_dev_handle_t s_dev;
static SemaphoreHandle_t s_mtx;
static StaticSemaphore_t s_mtx_buf;
static portMUX_TYPE s_init_lock = portMUX_INITIALIZER_UNLOCKED;

static bool s_reset_done;
static bool s_motion_on;
static bool s_app_accel_on;
static bool s_app_gyro_on;
static int32_t s_acc_lsb_per_g = 16384;

static void lock(void)
{
    if (!s_mtx) {
        taskENTER_CRITICAL(&s_init_lock);
        if (!s_mtx) {
            s_mtx = xSemaphoreCreateMutexStatic(&s_mtx_buf);
        }
        taskEXIT_CRITICAL(&s_init_lock);
    }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_mtx);
}

static esp_err_t read_regs(uint8_t reg, uint8_t *data, size_t n)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, data, n, 20);
}

static esp_err_t write_reg(uint8_t reg, uint8_t value)
{
    uint8_t data[] = { reg, value };
    return i2c_master_transmit(s_dev, data, sizeof(data), 20);
}

static esp_err_t ensure_dev(i2c_master_bus_handle_t bus)
{
    if (s_dev) return ESP_OK;
    if (!bus) return ESP_ERR_INVALID_ARG;
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = QMI8658_ADDR,
        .scl_speed_hz = 400000,
    };
    return i2c_master_bus_add_device(bus, &cfg, &s_dev);
}

static esp_err_t apply_power_locked(void)
{
    bool want_accel = s_motion_on || s_app_accel_on;
    bool want_gyro = s_app_gyro_on;
    bool high_rate = s_app_accel_on || s_app_gyro_on;

    if (!want_accel && !want_gyro) {
        return s_dev ? write_reg(QMI8658_REG_CTRL7, 0x00) : ESP_OK;
    }

    esp_err_t err;
    if (!s_reset_done) {
        uint8_t id = 0;
        if ((err = read_regs(QMI8658_REG_WHOAMI, &id, 1)) != ESP_OK) return err;
        if (id != QMI8658_WHO_AM_I) return ESP_ERR_NOT_FOUND;
        /* Reset also clears a previous firmware's FIFO/interrupt configuration. */
        if ((err = write_reg(QMI8658_REG_RESET, 0xb0)) != ESP_OK) return err;
        vTaskDelay(pdMS_TO_TICKS(20));
        uint8_t result = 0;
        if ((err = read_regs(QMI8658_REG_RST_RES, &result, 1)) != ESP_OK) return err;
        if (result != 0x80) return ESP_ERR_INVALID_RESPONSE;
        if ((err = write_reg(QMI8658_REG_CTRL1, 0x40)) != ESP_OK) return err;
        s_reset_done = true;
    }

    uint8_t ctrl2 = high_rate ? QMI8658_CTRL2_8G_125HZ : QMI8658_CTRL2_LP_2G_21HZ;
    if ((err = write_reg(QMI8658_REG_CTRL2, ctrl2)) != ESP_OK) return err;
    s_acc_lsb_per_g = high_rate ? 4096 : 16384;

    if (want_gyro) {
        if ((err = write_reg(QMI8658_REG_CTRL3, QMI8658_CTRL3_2048DPS_125HZ)) != ESP_OK) return err;
    }

    /* Disable data-ready interrupt routing: callers poll STATUS0. */
    uint8_t ctrl7 = 0x20 | (want_accel ? 0x01 : 0x00) | (want_gyro ? 0x02 : 0x00);
    return write_reg(QMI8658_REG_CTRL7, ctrl7);
}

esp_err_t muse_qmi8658_probe(i2c_master_bus_handle_t bus)
{
    lock();
    esp_err_t err = ensure_dev(bus);
    if (err == ESP_OK) {
        uint8_t id = 0;
        err = read_regs(QMI8658_REG_WHOAMI, &id, 1);
        if (err == ESP_OK && id != QMI8658_WHO_AM_I) {
            err = ESP_ERR_NOT_FOUND;
        }
    }
    unlock();
    return err;
}

esp_err_t muse_qmi8658_enable(i2c_master_bus_handle_t bus, bool enable)
{
    lock();
    esp_err_t err = ESP_OK;
    if (enable || s_dev) {
        err = ensure_dev(bus);
    }
    if (err == ESP_OK) {
        s_motion_on = enable;
        err = apply_power_locked();
        if (err != ESP_OK && enable) {
            s_motion_on = false;
        }
    }
    unlock();
    return err;
}

esp_err_t muse_qmi8658_app_set(i2c_master_bus_handle_t bus, bool accel_on, bool gyro_on)
{
    lock();
    esp_err_t err = ESP_OK;
    if (accel_on || gyro_on || s_dev) {
        err = ensure_dev(bus);
    }
    if (err == ESP_OK) {
        s_app_accel_on = accel_on;
        s_app_gyro_on = gyro_on;
        err = apply_power_locked();
        if (err != ESP_OK) {
            s_app_accel_on = false;
            s_app_gyro_on = false;
        }
    }
    unlock();
    return err;
}

esp_err_t muse_qmi8658_read(muse_motion_sample_t *out)
{
    lock();
    if (!s_dev) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t status = 0, data[6];
    esp_err_t err = read_regs(QMI8658_REG_STATUS0, &status, 1);
    if (err == ESP_OK && !(status & 1)) {
        err = ESP_ERR_NOT_FINISHED;
    }
    if (err == ESP_OK) {
        err = read_regs(QMI8658_REG_AX_L, data, sizeof(data));
    }
    int32_t lsb = s_acc_lsb_per_g;
    unlock();
    if (err != ESP_OK) return err;

    int16_t *axes[] = { &out->x, &out->y, &out->z };
    for (int i = 0; i < 3; i++) {
        int16_t raw = (int16_t)((uint16_t)data[2 * i] | ((uint16_t)data[2 * i + 1] << 8));
        *axes[i] = (int16_t)((int32_t)raw * 1000 / lsb);
    }
    return ESP_OK;
}

esp_err_t muse_qmi8658_read_ag(float acc_g[3], float gyr_dps[3], bool read_gyro)
{
    lock();
    if (!s_dev) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t status = 0;
    esp_err_t err = read_regs(QMI8658_REG_STATUS0, &status, 1);
    if (err == ESP_OK) {
        uint8_t want = read_gyro ? 0x03 : 0x01;
        if ((status & want) == 0) {
            err = ESP_ERR_NOT_FINISHED;
        }
    }
    uint8_t data[12] = {0};
    if (err == ESP_OK) {
        err = read_regs(QMI8658_REG_AX_L, data, read_gyro ? 12 : 6);
    }
    float acc_scale = 1.0f / (float)s_acc_lsb_per_g;
    unlock();
    if (err != ESP_OK) return err;

    if (acc_g) {
        for (int i = 0; i < 3; i++) {
            int16_t raw = (int16_t)((uint16_t)data[2 * i] | ((uint16_t)data[2 * i + 1] << 8));
            acc_g[i] = (float)raw * acc_scale;
        }
    }
    if (read_gyro && gyr_dps) {
        for (int i = 0; i < 3; i++) {
            int16_t raw = (int16_t)((uint16_t)data[6 + 2 * i] | ((uint16_t)data[6 + 2 * i + 1] << 8));
            gyr_dps[i] = (float)raw * (1.0f / 16.0f);
        }
    }
    return ESP_OK;
}
