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
 * Wireless app auto-sync over HTTPS (Cloudflare Worker portal -> LittleFS).
 * Runs exclusively on the muse_apps_store task so catalog access and flash
 * writes stay serialized. All buffers (manifest JSON, parsed structs, and
 * downloaded .wasm binaries) live in PSRAM to preserve internal DMA RAM.
 */

#include "muse_apps_sync.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "muse_apps_catalog.h"
#include "muse_apps_priv.h"
#include "nvs.h"

static const char *TAG = "muse_apps_sync";

#define NVS_SPACE "muse_apps"
#define NVS_URL_KEY "sync_url"
#define NVS_TOKEN_KEY "sync_token"
#define NVS_ETAG_KEY "sync_etag"

#define MANIFEST_MAX_BYTES (32 * 1024)
#define HTTP_TIMEOUT_MS 15000

static bool (*s_wifi_is_connected)(void);
static atomic_bool s_auto_synced;

static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static muse_apps_sync_state_t s_state = MUSE_APPS_SYNC_IDLE;
static char s_status_msg[80];
static uint32_t s_status_gen;

static void set_status(muse_apps_sync_state_t state, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void set_status(muse_apps_sync_state_t state, const char *fmt, ...)
{
    char buf[sizeof(s_status_msg)];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    portENTER_CRITICAL(&s_status_mux);
    s_state = state;
    snprintf(s_status_msg, sizeof(s_status_msg), "%s", buf);
    s_status_gen++;
    portEXIT_CRITICAL(&s_status_mux);
}

uint32_t muse_apps_sync_status(muse_apps_sync_state_t *state, char *msg, size_t msg_cap)
{
    uint32_t gen;
    portENTER_CRITICAL(&s_status_mux);
    if (state) *state = s_state;
    if (msg && msg_cap) snprintf(msg, msg_cap, "%s", s_status_msg);
    gen = s_status_gen;
    portEXIT_CRITICAL(&s_status_mux);
    return gen;
}

/* ---- NVS helpers ---- */

static bool nvs_read_str(const char *key, char *out, size_t cap)
{
    if (!out || !cap) return false;
    out[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NVS_SPACE, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = cap;
    esp_err_t err = nvs_get_str(h, key, out, &len);
    nvs_close(h);
    if (err != ESP_OK) {
        out[0] = '\0';
        return false;
    }
    return out[0] != '\0';
}

static bool nvs_write_str(const char *key, const char *val)
{
    nvs_handle_t h;
    if (nvs_open(NVS_SPACE, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err;
    if (!val || !val[0]) {
        err = nvs_erase_key(h, key);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    } else {
        err = nvs_set_str(h, key, val);
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}

bool muse_apps_sync_get_url(char *out, size_t cap)
{
    if (nvs_read_str(NVS_URL_KEY, out, cap)) return true;
#ifdef CONFIG_MUSE_APPS_SYNC_URL
    if (CONFIG_MUSE_APPS_SYNC_URL[0]) {
        snprintf(out, cap, "%s", CONFIG_MUSE_APPS_SYNC_URL);
        return true;
    }
#endif
    if (out && cap) out[0] = '\0';
    return false;
}

bool muse_apps_sync_set_url(const char *url)
{
    if (url && strlen(url) >= MUSE_APPS_SYNC_URL_MAX) return false;
    bool ok = nvs_write_str(NVS_URL_KEY, url);
    if (ok) nvs_write_str(NVS_ETAG_KEY, NULL);
    return ok;
}

bool muse_apps_sync_get_token(char *out, size_t cap)
{
    if (nvs_read_str(NVS_TOKEN_KEY, out, cap)) return true;
#ifdef CONFIG_MUSE_APPS_SYNC_TOKEN
    if (CONFIG_MUSE_APPS_SYNC_TOKEN[0]) {
        snprintf(out, cap, "%s", CONFIG_MUSE_APPS_SYNC_TOKEN);
        return true;
    }
#endif
    if (out && cap) out[0] = '\0';
    return false;
}

bool muse_apps_sync_set_token(const char *token)
{
    if (token && strlen(token) >= MUSE_APPS_SYNC_TOKEN_MAX) return false;
    bool ok = nvs_write_str(NVS_TOKEN_KEY, token);
    if (ok) nvs_write_str(NVS_ETAG_KEY, NULL);
    return ok;
}

void muse_apps_sync_set_wifi_check(bool (*is_connected)(void))
{
    s_wifi_is_connected = is_connected;
}

void muse_apps_sync_on_wifi_connected(void)
{
    /* Called from Wi-Fi event loop: must stay short with zero flash I/O. */
    if (atomic_load(&s_auto_synced)) return;
    muse_apps_origin_t origin = {.from = MUSE_APPS_FROM_VIEW};
    (void)muse_apps_store_sync(&origin, true);
}

/* ---- HTTP helpers (PSRAM buffers + certificate bundle) ---- */

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
    bool overflow;
    char etag[MUSE_APPS_SYNC_ETAG_MAX];
} http_buf_t;

static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    http_buf_t *hb = (http_buf_t *)evt->user_data;
    if (!hb) return ESP_OK;

    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value) {
        if (!strcasecmp(evt->header_key, "ETag")) {
            snprintf(hb->etag, sizeof(hb->etag), "%s", evt->header_value);
        }
    } else if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        if (hb->len + (size_t)evt->data_len > hb->cap) {
            hb->overflow = true;
            return ESP_FAIL;
        }
        memcpy(hb->buf + hb->len, evt->data, (size_t)evt->data_len);
        hb->len += (size_t)evt->data_len;
    }
    return ESP_OK;
}

static int http_get_to_psram(const char *url, const char *token, const char *if_none_match,
                             size_t max_bytes, uint8_t **out_buf, size_t *out_len,
                             char *out_etag, size_t out_etag_cap, char *err, size_t err_len)
{
    *out_buf = NULL;
    *out_len = 0;
    if (out_etag && out_etag_cap) out_etag[0] = '\0';

    uint8_t *buf = heap_caps_malloc(max_bytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        snprintf(err, err_len, "out of PSRAM");
        return -1;
    }

    http_buf_t hb = {.buf = buf, .len = 0, .cap = max_bytes, .overflow = false};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = on_http_event,
        .user_data = &hb,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        free(buf);
        snprintf(err, err_len, "http init failed");
        return -1;
    }

    if (token && token[0]) {
        char auth[MUSE_APPS_SYNC_TOKEN_MAX + 16];
        snprintf(auth, sizeof(auth), "Bearer %s", token);
        esp_http_client_set_header(client, "Authorization", auth);
    }
    if (if_none_match && if_none_match[0]) {
        esp_http_client_set_header(client, "If-None-Match", if_none_match);
    }

    esp_err_t rc = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (hb.overflow) {
        free(buf);
        snprintf(err, err_len, "response exceeds %u KB", (unsigned)(max_bytes / 1024));
        return -1;
    }
    if (rc != ESP_OK) {
        free(buf);
        snprintf(err, err_len, "HTTP error: %s", esp_err_to_name(rc));
        return -1;
    }

    if (out_etag && out_etag_cap && hb.etag[0]) {
        snprintf(out_etag, out_etag_cap, "%s", hb.etag);
    }

    buf[hb.len] = '\0';
    *out_buf = buf;
    *out_len = hb.len;
    return status;
}

static cJSON *sync_ok_reply(bool not_modified, int installed, int removed)
{
    cJSON *res = cJSON_CreateObject();
    cJSON_AddBoolToObject(res, "ok", true);
    cJSON *p = cJSON_AddObjectToObject(res, "payload");
    cJSON_AddBoolToObject(p, "not_modified", not_modified);
    cJSON_AddNumberToObject(p, "installed", installed);
    cJSON_AddNumberToObject(p, "removed", removed);
    return res;
}

cJSON *muse_apps_sync_execute(bool auto_trigger, size_t (*free_bytes_fn)(void), void (*publish_fn)(void))
{
    char url[MUSE_APPS_SYNC_URL_MAX] = "";
    char token[MUSE_APPS_SYNC_TOKEN_MAX] = "";
    char etag[MUSE_APPS_SYNC_ETAG_MAX] = "";

    if (!muse_apps_sync_get_url(url, sizeof(url))) {
        if (!auto_trigger) {
            set_status(MUSE_APPS_SYNC_ERR, "Sync URL not set");
        }
        return muse_apps_error("not_configured", "set app.sync.url=<url> first");
    }

    if (s_wifi_is_connected && !s_wifi_is_connected()) {
        if (!auto_trigger) {
            set_status(MUSE_APPS_SYNC_ERR, "No Wi-Fi");
        }
        return muse_apps_error("offline", "Wi-Fi is not connected");
    }

    muse_apps_sync_get_token(token, sizeof(token));
    nvs_read_str(NVS_ETAG_KEY, etag, sizeof(etag));

    set_status(MUSE_APPS_SYNC_RUNNING, "Syncing...");
    ESP_LOGI(TAG, "syncing apps from %s (%s)", url, auto_trigger ? "auto" : "manual");

    uint8_t *body = NULL;
    size_t body_len = 0;
    char new_etag[MUSE_APPS_SYNC_ETAG_MAX] = "";
    char err[160] = "";

    int status = http_get_to_psram(url, token, etag, MANIFEST_MAX_BYTES,
                                   &body, &body_len, new_etag, sizeof(new_etag), err, sizeof(err));
    if (status < 0) {
        ESP_LOGW(TAG, "manifest fetch failed: %s", err);
        set_status(MUSE_APPS_SYNC_ERR, "%s", err);
        return muse_apps_error("fetch_failed", err);
    }

    if (status == 304) {
        free(body);
        atomic_store(&s_auto_synced, true);
        set_status(MUSE_APPS_SYNC_OK, "Up to date");
        ESP_LOGI(TAG, "apps up to date (304 Not Modified)");
        return sync_ok_reply(true, 0, 0);
    }

    if (status != 200) {
        free(body);
        snprintf(err, sizeof(err), status == 401 ? "Auth failed (401)" : "HTTP %d", status);
        ESP_LOGW(TAG, "manifest HTTP %d", status);
        set_status(MUSE_APPS_SYNC_ERR, "%s", err);
        return muse_apps_error("http_error", err);
    }

    muse_apps_sync_manifest_t *manifest = heap_caps_calloc(1, sizeof(*manifest), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    muse_apps_sync_plan_t *plan = heap_caps_calloc(1, sizeof(*plan), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    muse_apps_entry_t *installed = heap_caps_calloc(MUSE_APPS_MAX, sizeof(*installed), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (!manifest || !plan || !installed) {
        free(body);
        free(manifest);
        free(plan);
        free(installed);
        set_status(MUSE_APPS_SYNC_ERR, "Out of PSRAM");
        return muse_apps_error("out_of_memory", "out of PSRAM");
    }

    bool ok = muse_apps_sync_parse_manifest((const char *)body, manifest, err, sizeof(err));
    free(body);
    if (!ok) {
        free(manifest);
        free(plan);
        free(installed);
        ESP_LOGW(TAG, "manifest parse failed: %s", err);
        set_status(MUSE_APPS_SYNC_ERR, "%s", err);
        return muse_apps_error("bad_manifest", err);
    }

    int cur_count = muse_apps_catalog_count();
    for (int i = 0; i < cur_count && i < MUSE_APPS_MAX; i++) {
        installed[i] = *muse_apps_catalog_get(i);
    }
    muse_apps_sync_compute_diff(manifest, installed, cur_count, plan);
    free(installed);

    int removed_count = 0;
    int installed_count = 0;
    int error_count = 0;
    char last_err[128] = "";

    /* Remove obsolete apps first (after successful manifest fetch) to free
     * LittleFS space and app slots before installing new or updated apps. */
    for (int i = 0; i < plan->remove_count; i++) {
        const char *rid = plan->remove_ids[i];
        muse_apps_stop_installed(rid);
        bool removed = false;
        char rerr[128] = "";
        const char *code = muse_apps_catalog_remove(rid, &removed, rerr, sizeof(rerr));
        if (code) {
            ESP_LOGW(TAG, "remove %s failed: %s (%s)", rid, code, rerr);
            snprintf(last_err, sizeof(last_err), "Remove %s failed", rid);
            error_count++;
        } else if (removed) {
            ESP_LOGI(TAG, "removed %s", rid);
            removed_count++;
        }
    }

    /* Download and install new or changed apps. */
    for (int i = 0; i < plan->install_count; i++) {
        const muse_apps_sync_item_t *item = &manifest->apps[plan->install_idx[i]];
        char app_url[MUSE_APPS_SYNC_URL_MAX];
        if (!muse_apps_sync_resolve_url(url, item->url, app_url, sizeof(app_url))) {
            ESP_LOGW(TAG, "bad url for %s", item->id);
            snprintf(last_err, sizeof(last_err), "Bad URL: %s", item->id);
            error_count++;
            continue;
        }

        uint8_t *wasm = NULL;
        size_t wasm_len = 0;
        char derr[128] = "";
        int rc = http_get_to_psram(app_url, token, NULL, MUSE_APPS_SYNC_APP_MAX_BYTES,
                                   &wasm, &wasm_len, NULL, 0, derr, sizeof(derr));
        if (rc != 200 || !wasm) {
            free(wasm);
            ESP_LOGW(TAG, "download %s failed (status=%d): %s", item->id, rc, derr);
            snprintf(last_err, sizeof(last_err), "Download %s failed", item->id);
            error_count++;
            continue;
        }

        char got_sha[MUSE_APPS_SHA_HEX + 1];
        muse_apps_sha256_hex(wasm, wasm_len, got_sha);
        if (strcasecmp(got_sha, item->sha256) != 0) {
            free(wasm);
            ESP_LOGW(TAG, "sha256 mismatch for %s", item->id);
            snprintf(last_err, sizeof(last_err), "Hash mismatch: %s", item->id);
            error_count++;
            continue;
        }

        bool changed = false;
        char ierr[128] = "";
        size_t avail = free_bytes_fn ? free_bytes_fn() : SIZE_MAX;
        const char *code = muse_apps_catalog_install(item->id, item->name, item->icon, item->color,
                                                     wasm, wasm_len, item->sha256, avail,
                                                     &changed, ierr, sizeof(ierr));
        free(wasm);
        if (code) {
            ESP_LOGW(TAG, "install %s failed: %s (%s)", item->id, code, ierr);
            snprintf(last_err, sizeof(last_err), "%s: %s", item->id, code);
            error_count++;
        } else {
            ESP_LOGI(TAG, "installed %s (%u bytes)", item->id, (unsigned)wasm_len);
            installed_count++;
        }
    }

    free(manifest);
    free(plan);

    if (publish_fn) publish_fn();

    if (error_count == 0) {
        if (new_etag[0]) {
            nvs_write_str(NVS_ETAG_KEY, new_etag);
        }
        atomic_store(&s_auto_synced, true);
        int total_changes = installed_count + removed_count;
        if (total_changes > 0) {
            set_status(MUSE_APPS_SYNC_OK, "Updated %d %s", total_changes, total_changes == 1 ? "app" : "apps");
        } else {
            set_status(MUSE_APPS_SYNC_OK, "Up to date");
        }
        ESP_LOGI(TAG, "sync complete: +%d -%d", installed_count, removed_count);
        return sync_ok_reply(false, installed_count, removed_count);
    }

    set_status(MUSE_APPS_SYNC_ERR, "%s", last_err[0] ? last_err : "Sync failed");
    return muse_apps_error("sync_partial", last_err[0] ? last_err : "one or more apps failed to sync");
}
