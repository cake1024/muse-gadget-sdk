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
 * QMI8658 6-axis IMU as the well-known accel and gyro devices.
 * Shares the chip safely with qmi8658_motion.c (lift-to-wake / face-down-quiet).
 */

#include "qmi8658_device.h"
#include "qmi8658_motion.h"
#include "imu_events.h"
#include "capabilities_registry.h"

#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

static const char *TAG = "qmi8658";

#define ODR_HZ          100
#define POLL_US         10000    /* 100 Hz polling against 125 Hz sensor ODR */
#define RETRY_US        2000
#define FRESH_US        250000
#define TASK_STACK      4096
#define TASK_PRIORITY   4

enum { DEV_ACCEL, DEV_GYRO, DEV_N };

typedef struct {
    bool on[DEV_N];
    int rate[DEV_N];
} want_t;

typedef struct {
    qmi8658_device_cfg_t cfg;
    TaskHandle_t task;
    want_t want;
    want_t applied;
    bool failed;
    float acc[3], gyr[3];
    int64_t acc_us, gyr_us;
    int64_t next_us;
    int phase[DEV_N];
    unsigned io_errors;
    imu_events_t events;
} qmi_state_t;

static EXT_RAM_BSS_ATTR qmi_state_t s;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static int imu_read(const capability_t *dev, float *values);
static int imu_start(const capability_t *dev, int rate_hz);
static void imu_stop(const capability_t *dev);

static const capability_field_t s_accel_fields[] = {
    {"x", "g", -8, 8},
    {"y", "g", -8, 8},
    {"z", "g", -8, 8},
};
static const char *const s_accel_events[] = {
    "tap", "double_tap", "shake", "face_up", "face_down",
    "tilt_left", "tilt_right", "upright", "upside_down",
};
static const capability_field_t s_gyro_fields[] = {
    {"x", "deg/s", -2000, 2000},
    {"y", "deg/s", -2000, 2000},
    {"z", "deg/s", -2000, 2000},
};

static const capability_t s_devs[DEV_N] = {
    [DEV_ACCEL] = {
        .name = "accel",
        .desc = "Accelerometer (QMI8658), in g, in the screen's frame: x right, y up, z out of the screen. "
                "Held orientations use the top of the display as 12 o'clock: tilt_left at 9, tilt_right at 3, "
                "upright at 12, upside_down at 6. Face up and down refer to the glass facing the ceiling or floor.",
        .fields = s_accel_fields,
        .n_fields = 3,
        .rate = ODR_HZ,
        .events = s_accel_events,
        .n_events = 9,
        .read = imu_read,
        .start = imu_start,
        .stop = imu_stop,
    },
    [DEV_GYRO] = {
        .name = "gyro",
        .desc = "Gyroscope (QMI8658), in degrees a second about accel's axes.",
        .fields = s_gyro_fields,
        .n_fields = 3,
        .rate = ODR_HZ,
        .read = imu_read,
        .start = imu_start,
        .stop = imu_stop,
    },
};

static void map_axes(const float raw[3], float out[3])
{
    for (int i = 0; i < 3; i++) {
        out[i] = raw[s.cfg.axis[i]] * (float)s.cfg.sign[i];
    }
}

static bool thin(int dev_idx)
{
    int rate = s.applied.rate[dev_idx];
    if (rate <= 0) return false;
    if (rate >= ODR_HZ) return true;
    s.phase[dev_idx] += rate;
    if (s.phase[dev_idx] < ODR_HZ) return false;
    s.phase[dev_idx] -= ODR_HZ;
    return true;
}

static void apply(const want_t *w)
{
    bool want_acc = w->on[DEV_ACCEL];
    bool want_gyr = w->on[DEV_GYRO];
    esp_err_t err = muse_qmi8658_app_set(s.cfg.bus, want_acc, want_gyr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "app_set(%d,%d) failed: %s", want_acc, want_gyr, esp_err_to_name(err));
        if (want_acc || want_gyr) {
            taskENTER_CRITICAL(&s_lock);
            s.failed = true;
            taskEXIT_CRITICAL(&s_lock);
        }
        memset(&s.applied, 0, sizeof(s.applied));
        return;
    }
    if (want_acc && !s.applied.on[DEV_ACCEL]) {
        imu_events_init(&s.events);
    }
    for (int i = 0; i < DEV_N; i++) {
        if (w->on[i] && (!s.applied.on[i] || w->rate[i] != s.applied.rate[i])) {
            s.phase[i] = ODR_HZ;   /* emit first sample promptly */
        }
    }
    s.applied = *w;
    s.next_us = esp_timer_get_time();
}

static void sample(int64_t now)
{
    float raw_acc[3] = {0}, raw_gyr[3] = {0};
    bool need_gyr = s.applied.on[DEV_GYRO];
    esp_err_t err = muse_qmi8658_read_ag(raw_acc, raw_gyr, need_gyr);
    if (err == ESP_ERR_NOT_FINISHED) {
        s.next_us = now + RETRY_US;
        return;
    }
    if (err != ESP_OK) {
        if (s.io_errors++ % 100 == 0) {
            ESP_LOGW(TAG, "read_ag failed: %s (%u)", esp_err_to_name(err), s.io_errors);
        }
        s.next_us = now + POLL_US;
        return;
    }
    s.io_errors = 0;
    s.next_us = now + POLL_US;

    float acc[3], gyr[3];
    map_axes(raw_acc, acc);
    if (need_gyr) {
        map_axes(raw_gyr, gyr);
    }

    taskENTER_CRITICAL(&s_lock);
    if (s.applied.on[DEV_ACCEL]) {
        memcpy(s.acc, acc, sizeof(acc));
        s.acc_us = now;
    }
    if (need_gyr) {
        memcpy(s.gyr, gyr, sizeof(gyr));
        s.gyr_us = now;
    }
    taskEXIT_CRITICAL(&s_lock);

    if (s.applied.on[DEV_ACCEL]) {
        if (thin(DEV_ACCEL)) {
            capabilities_registry_push(&s_devs[DEV_ACCEL], acc, 3);
        }
        unsigned ev = imu_events_feed(&s.events, acc);
        for (int b = 0; ev; b++, ev >>= 1) {
            if (ev & 1u) {
                capabilities_registry_event(&s_devs[DEV_ACCEL], b);
            }
        }
    }
    if (need_gyr && thin(DEV_GYRO)) {
        capabilities_registry_push(&s_devs[DEV_GYRO], gyr, 3);
    }
}

static void imu_task(void *arg)
{
    (void)arg;
    for (;;) {
        want_t w;
        taskENTER_CRITICAL(&s_lock);
        w = s.want;
        taskEXIT_CRITICAL(&s_lock);
        if (memcmp(&w, &s.applied, sizeof(w)) != 0) {
            apply(&w);
        }
        if (!s.applied.on[DEV_ACCEL] && !s.applied.on[DEV_GYRO]) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        int64_t now = esp_timer_get_time();
        if (now >= s.next_us) {
            sample(now);
        }
        int64_t wait_us = s.next_us - esp_timer_get_time();
        if (wait_us > 0) {
            TickType_t ticks = pdMS_TO_TICKS((wait_us + 999) / 1000);
            ulTaskNotifyTake(pdTRUE, ticks ? ticks : 1);
        }
    }
}

static int imu_read(const capability_t *dev, float *values)
{
    int i = (int)(dev - s_devs);
    int n = -1;
    int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_lock);
    if (i == DEV_ACCEL && s.want.on[i] && s.acc_us && now - s.acc_us < FRESH_US) {
        memcpy(values, s.acc, sizeof(s.acc));
        n = 3;
    } else if (i == DEV_GYRO && s.want.on[i] && s.gyr_us && now - s.gyr_us < FRESH_US) {
        memcpy(values, s.gyr, sizeof(s.gyr));
        n = 3;
    }
    taskEXIT_CRITICAL(&s_lock);
    return n;
}

static int imu_start(const capability_t *dev, int rate_hz)
{
    int i = (int)(dev - s_devs);
    if (i < 0 || i >= DEV_N) return -1;
    if (!s.task &&
        xTaskCreatePinnedToCoreWithCaps(imu_task, "qmi8658", TASK_STACK, NULL, TASK_PRIORITY, &s.task,
                                        tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s.task = NULL;
        ESP_LOGE(TAG, "no memory for QMI8658 task");
        return -1;
    }
    taskENTER_CRITICAL(&s_lock);
    bool failed = s.failed;
    if (!failed) {
        s.want.on[i] = true;
        s.want.rate[i] = rate_hz;
    }
    taskEXIT_CRITICAL(&s_lock);
    if (failed) return -1;
    xTaskNotifyGive(s.task);
    return 0;
}

static void imu_stop(const capability_t *dev)
{
    int i = (int)(dev - s_devs);
    if (i < 0 || i >= DEV_N) return;
    taskENTER_CRITICAL(&s_lock);
    s.want.on[i] = false;
    s.want.rate[i] = 0;
    taskEXIT_CRITICAL(&s_lock);
    if (s.task) {
        xTaskNotifyGive(s.task);
    }
}

bool qmi8658_device_register(const qmi8658_device_cfg_t *cfg)
{
    if (!cfg || !cfg->bus) return false;
    for (int i = 0; i < 3; i++) {
        if (cfg->axis[i] > 2 || (cfg->sign[i] != 1 && cfg->sign[i] != -1)) {
            ESP_LOGE(TAG, "bad axis map");
            return false;
        }
    }
    s.cfg = *cfg;
    esp_err_t err = muse_qmi8658_probe(cfg->bus);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "QMI8658 probe failed (%s): no IMU devices", esp_err_to_name(err));
        return false;
    }
    bool ok = true;
    for (int i = 0; i < DEV_N; i++) {
        ok = capabilities_registry_register(&s_devs[i]) && ok;
    }
    ESP_LOGI(TAG, "registered accel and gyro capabilities");
    return ok;
}
