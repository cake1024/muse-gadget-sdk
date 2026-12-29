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
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "muse_apps_sync_logic.h"

typedef enum {
    MUSE_APPS_SYNC_IDLE = 0,
    MUSE_APPS_SYNC_RUNNING,
    MUSE_APPS_SYNC_OK,
    MUSE_APPS_SYNC_ERR,
} muse_apps_sync_state_t;

/* NVS-backed configuration (namespace "muse_apps"), falling back to Kconfig defaults. */
bool muse_apps_sync_get_url(char *out, size_t cap);
bool muse_apps_sync_set_url(const char *url);
bool muse_apps_sync_get_token(char *out, size_t cap);
bool muse_apps_sync_set_token(const char *token);

/* Wi-Fi connectivity hook wired from main/muse_glue.c and main/app.c. */
void muse_apps_sync_set_wifi_check(bool (*is_connected)(void));
void muse_apps_sync_on_wifi_connected(void);

/* Thread-safe status snapshot for the launcher. Returns a monotonic generation
 * number so callers can detect changes without string comparisons. */
uint32_t muse_apps_sync_status(muse_apps_sync_state_t *state, char *msg, size_t msg_cap);

/* Executes a full sync cycle on the muse_apps_store task. Returns a cJSON
 * reply object suitable for muse_apps_reply(). */
cJSON *muse_apps_sync_execute(bool auto_trigger, size_t (*free_bytes_fn)(void), void (*publish_fn)(void));
