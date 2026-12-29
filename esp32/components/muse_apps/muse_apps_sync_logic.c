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

#include "muse_apps_sync_logic.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"

static bool fail(char *err, size_t err_len, const char *msg)
{
    if (err && err_len) {
        snprintf(err, err_len, "%s", msg);
    }
    return false;
}

static bool valid_id(const char *id)
{
    if (!id) return false;
    size_t n = strlen(id);
    if (!n || n >= MUSE_APPS_ID_MAX) return false;
    for (const char *c = id; *c; c++) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')) {
            return false;
        }
    }
    return true;
}

static bool valid_sha256(const char *sha)
{
    if (!sha || strlen(sha) != MUSE_APPS_SHA_HEX) return false;
    for (size_t i = 0; i < MUSE_APPS_SHA_HEX; i++) {
        if (!isxdigit((unsigned char)sha[i])) return false;
    }
    return true;
}

static void copy_lower_sha(char dst[MUSE_APPS_SHA_HEX + 1], const char *src)
{
    for (size_t i = 0; i < MUSE_APPS_SHA_HEX; i++) {
        dst[i] = (char)tolower((unsigned char)src[i]);
    }
    dst[MUSE_APPS_SHA_HEX] = '\0';
}

bool muse_apps_sync_parse_manifest(const char *json, muse_apps_sync_manifest_t *out, char *err, size_t err_len)
{
    if (!json || !out) return fail(err, err_len, "invalid arguments");
    memset(out, 0, sizeof(*out));

    cJSON *root = cJSON_Parse(json);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return fail(err, err_len, "bad manifest JSON");
    }

    cJSON *ver = cJSON_GetObjectItem(root, "version");
    if (cJSON_IsNumber(ver)) {
        out->version = ver->valueint;
    }

    cJSON *apps = cJSON_GetObjectItem(root, "apps");
    if (!cJSON_IsArray(apps)) {
        cJSON_Delete(root);
        return fail(err, err_len, "manifest missing apps array");
    }

    int count = cJSON_GetArraySize(apps);
    if (count > MUSE_APPS_MAX) {
        cJSON_Delete(root);
        return fail(err, err_len, "manifest exceeds 24-app limit");
    }

    cJSON *item = NULL;
    cJSON_ArrayForEach(item, apps) {
        if (!cJSON_IsObject(item)) {
            cJSON_Delete(root);
            return fail(err, err_len, "manifest app entry is not an object");
        }
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(item, "name"));
        const char *icon = cJSON_GetStringValue(cJSON_GetObjectItem(item, "icon"));
        const char *color = cJSON_GetStringValue(cJSON_GetObjectItem(item, "color"));
        const char *sha = cJSON_GetStringValue(cJSON_GetObjectItem(item, "sha256"));
        const char *url = cJSON_GetStringValue(cJSON_GetObjectItem(item, "url"));
        cJSON *bytes_j = cJSON_GetObjectItem(item, "bytes");

        if (!valid_id(id)) {
            cJSON_Delete(root);
            return fail(err, err_len, "manifest has invalid app id");
        }
        for (int k = 0; k < out->count; k++) {
            if (!strcmp(out->apps[k].id, id)) {
                cJSON_Delete(root);
                return fail(err, err_len, "manifest has duplicate app id");
            }
        }
        if (!valid_sha256(sha)) {
            cJSON_Delete(root);
            return fail(err, err_len, "manifest has invalid sha256");
        }
        if (!cJSON_IsNumber(bytes_j) || bytes_j->valuedouble <= 0 ||
            bytes_j->valuedouble > (double)MUSE_APPS_SYNC_APP_MAX_BYTES) {
            cJSON_Delete(root);
            return fail(err, err_len, "manifest app size out of range");
        }
        if (!url || !url[0] || strlen(url) >= MUSE_APPS_SYNC_URL_MAX) {
            cJSON_Delete(root);
            return fail(err, err_len, "manifest has invalid app url");
        }

        muse_apps_sync_item_t *dst = &out->apps[out->count++];
        snprintf(dst->id, sizeof(dst->id), "%s", id);
        snprintf(dst->name, sizeof(dst->name), "%s", (name && name[0]) ? name : id);
        if (icon && icon[0]) {
            snprintf(dst->icon, sizeof(dst->icon), "%s", icon);
        }
        if (color && color[0]) {
            snprintf(dst->color, sizeof(dst->color), "%s", color);
        }
        copy_lower_sha(dst->sha256, sha);
        dst->bytes = (uint32_t)bytes_j->valuedouble;
        snprintf(dst->url, sizeof(dst->url), "%s", url);
    }

    cJSON_Delete(root);
    return true;
}

void muse_apps_sync_compute_diff(const muse_apps_sync_manifest_t *remote, const muse_apps_entry_t *installed,
                                 int installed_count, muse_apps_sync_plan_t *plan)
{
    if (!remote || !plan) return;
    memset(plan, 0, sizeof(*plan));
    if (installed_count < 0) installed_count = 0;

    /* Installed apps absent from remote manifest -> remove. */
    for (int i = 0; i < installed_count; i++) {
        bool found = false;
        for (int j = 0; j < remote->count; j++) {
            if (!strcmp(installed[i].id, remote->apps[j].id)) {
                found = true;
                break;
            }
        }
        if (!found && plan->remove_count < MUSE_APPS_MAX) {
            snprintf(plan->remove_ids[plan->remove_count++], MUSE_APPS_ID_MAX, "%s", installed[i].id);
        }
    }

    /* Remote apps not installed, or with a different sha256 -> download & install. */
    for (int j = 0; j < remote->count; j++) {
        const muse_apps_entry_t *cur = NULL;
        for (int i = 0; i < installed_count; i++) {
            if (!strcmp(installed[i].id, remote->apps[j].id)) {
                cur = &installed[i];
                break;
            }
        }
        bool needs_install = !cur || strcasecmp(cur->sha256, remote->apps[j].sha256) != 0;
        if (needs_install && plan->install_count < MUSE_APPS_MAX) {
            plan->install_idx[plan->install_count++] = j;
        }
    }
}

bool muse_apps_sync_resolve_url(const char *base_url, const char *app_url, char *out, size_t cap)
{
    if (!app_url || !app_url[0] || !out || cap < 16) return false;
    if (!strncmp(app_url, "https://", 8) || !strncmp(app_url, "http://", 7)) {
        int n = snprintf(out, cap, "%s", app_url);
        return n > 0 && (size_t)n < cap;
    }
    if (app_url[0] != '/' || !base_url) return false;
    const char *scheme = strstr(base_url, "://");
    if (!scheme) return false;
    const char *host_start = scheme + 3;
    const char *path_start = strchr(host_start, '/');
    size_t origin_len = path_start ? (size_t)(path_start - base_url) : strlen(base_url);
    if (origin_len == 0 || origin_len + strlen(app_url) >= cap) return false;
    memcpy(out, base_url, origin_len);
    strcpy(out + origin_len, app_url);
    return true;
}
