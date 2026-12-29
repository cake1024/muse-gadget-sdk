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
 * Pure C manifest parsing, diff planning, and URL resolution for wireless app
 * sync. Kept free of ESP-IDF runtime dependencies so esp32/tests/test_app_sync.py
 * can compile and exercise it directly on the host.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "muse_apps_catalog.h"

#define MUSE_APPS_SYNC_URL_MAX 256
#define MUSE_APPS_SYNC_TOKEN_MAX 128
#define MUSE_APPS_SYNC_ETAG_MAX 96
#define MUSE_APPS_SYNC_APP_MAX_BYTES (256 * 1024)

typedef struct {
    char id[MUSE_APPS_ID_MAX];
    char name[MUSE_APPS_NAME_MAX];
    char icon[MUSE_APPS_LOOK_MAX];
    char color[MUSE_APPS_LOOK_MAX];
    char sha256[MUSE_APPS_SHA_HEX + 1];
    uint32_t bytes;
    char url[MUSE_APPS_SYNC_URL_MAX];
} muse_apps_sync_item_t;

typedef struct {
    int version;
    int count;
    muse_apps_sync_item_t apps[MUSE_APPS_MAX];
} muse_apps_sync_manifest_t;

typedef struct {
    int install_idx[MUSE_APPS_MAX];
    int install_count;
    char remove_ids[MUSE_APPS_MAX][MUSE_APPS_ID_MAX];
    int remove_count;
} muse_apps_sync_plan_t;

/* Parses the JSON returned by GET /api/sync into `out`.
 * Returns true on success; false with a short message in `err`. */
bool muse_apps_sync_parse_manifest(const char *json, muse_apps_sync_manifest_t *out, char *err, size_t err_len);

/* Computes which remote apps need to be downloaded/installed (new or changed
 * sha256) and which installed apps should be removed (absent from remote). */
void muse_apps_sync_compute_diff(const muse_apps_sync_manifest_t *remote, const muse_apps_entry_t *installed,
                                 int installed_count, muse_apps_sync_plan_t *plan);

/* Resolves an item's `url` (absolute http/https or root-relative `/...`)
 * against `base_url` (e.g. `https://portal.example.com/api/sync`). */
bool muse_apps_sync_resolve_url(const char *base_url, const char *app_url, char *out, size_t cap);
