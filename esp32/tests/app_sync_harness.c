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

/* Host unit tests for components/muse_apps/muse_apps_sync_logic.c. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "muse_apps_sync_logic.h"

static int failures;

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond);                           \
            failures++;                                                                       \
        }                                                                                     \
    } while (0)

#define SHA_A "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define SHA_B "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define SHA_C "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"
#define SHA_B2 "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"

static void test_parse_valid(void)
{
    const char *json =
        "{"
        "  \"version\": 7,"
        "  \"apps\": ["
        "    {\"id\":\"neon-dice\",\"name\":\"Neon Dice\",\"icon\":\"dice\",\"color\":\"orange\","
        "     \"sha256\":\"" SHA_A "\",\"bytes\":42000,\"url\":\"https://portal.test/api/apps/neon-dice.wasm\"},"
        "    {\"id\":\"tempo-buddy\",\"name\":\"Tempo Buddy\","
        "     \"sha256\":\"" SHA_B2 "\",\"bytes\":51200,\"url\":\"/api/apps/tempo-buddy.wasm\"}"
        "  ]"
        "}";

    muse_apps_sync_manifest_t m;
    char err[128] = "";
    CHECK(muse_apps_sync_parse_manifest(json, &m, err, sizeof(err)));
    CHECK(m.version == 7);
    CHECK(m.count == 2);
    CHECK(!strcmp(m.apps[0].id, "neon-dice"));
    CHECK(!strcmp(m.apps[0].name, "Neon Dice"));
    CHECK(!strcmp(m.apps[0].icon, "dice"));
    CHECK(!strcmp(m.apps[0].color, "orange"));
    CHECK(!strcmp(m.apps[0].sha256, SHA_A));
    CHECK(m.apps[0].bytes == 42000);
    CHECK(!strcmp(m.apps[1].id, "tempo-buddy"));
    CHECK(m.apps[1].icon[0] == '\0');
    CHECK(m.apps[1].color[0] == '\0');
    CHECK(!strcmp(m.apps[1].sha256, SHA_B)); /* normalized to lowercase */
}

static void test_parse_invalid(void)
{
    muse_apps_sync_manifest_t m;
    char err[128] = "";

    CHECK(!muse_apps_sync_parse_manifest("not json", &m, err, sizeof(err)));
    CHECK(!muse_apps_sync_parse_manifest("{\"version\":1}", &m, err, sizeof(err)));

    /* Invalid ID (uppercase) */
    CHECK(!muse_apps_sync_parse_manifest(
        "{\"version\":1,\"apps\":[{\"id\":\"BadId\",\"sha256\":\"" SHA_A "\",\"bytes\":100,\"url\":\"/a.wasm\"}]}",
        &m, err, sizeof(err)));

    /* Duplicate ID */
    CHECK(!muse_apps_sync_parse_manifest(
        "{\"version\":1,\"apps\":["
        "{\"id\":\"dup\",\"sha256\":\"" SHA_A "\",\"bytes\":100,\"url\":\"/a.wasm\"},"
        "{\"id\":\"dup\",\"sha256\":\"" SHA_B "\",\"bytes\":100,\"url\":\"/a.wasm\"}"
        "]}",
        &m, err, sizeof(err)));

    /* Bad sha256 */
    CHECK(!muse_apps_sync_parse_manifest(
        "{\"version\":1,\"apps\":[{\"id\":\"ok\",\"sha256\":\"1234\",\"bytes\":100,\"url\":\"/a.wasm\"}]}",
        &m, err, sizeof(err)));

    /* Oversized (>256 KB) */
    CHECK(!muse_apps_sync_parse_manifest(
        "{\"version\":1,\"apps\":[{\"id\":\"big\",\"sha256\":\"" SHA_A "\",\"bytes\":300000,\"url\":\"/a.wasm\"}]}",
        &m, err, sizeof(err)));

    /* Missing URL */
    CHECK(!muse_apps_sync_parse_manifest(
        "{\"version\":1,\"apps\":[{\"id\":\"nourl\",\"sha256\":\"" SHA_A "\",\"bytes\":100}]}",
        &m, err, sizeof(err)));
}

static void test_diff_logic(void)
{
    const char *json =
        "{"
        "  \"version\": 3,"
        "  \"apps\": ["
        "    {\"id\":\"keep\",\"name\":\"Keep\",\"sha256\":\"" SHA_A "\",\"bytes\":1000,\"url\":\"/api/apps/keep.wasm\"},"
        "    {\"id\":\"update\",\"name\":\"Update\",\"sha256\":\"" SHA_C "\",\"bytes\":2000,\"url\":\"/api/apps/update.wasm\"},"
        "    {\"id\":\"added\",\"name\":\"Added\",\"sha256\":\"" SHA_B "\",\"bytes\":3000,\"url\":\"/api/apps/added.wasm\"}"
        "  ]"
        "}";
    muse_apps_sync_manifest_t remote;
    char err[128] = "";
    CHECK(muse_apps_sync_parse_manifest(json, &remote, err, sizeof(err)));

    muse_apps_entry_t installed[3];
    memset(installed, 0, sizeof(installed));
    strcpy(installed[0].id, "keep");
    strcpy(installed[0].sha256, SHA_A);
    strcpy(installed[1].id, "update");
    strcpy(installed[1].sha256, SHA_B); /* different from SHA_C */
    strcpy(installed[2].id, "obsolete");
    strcpy(installed[2].sha256, SHA_A);

    muse_apps_sync_plan_t plan;
    muse_apps_sync_compute_diff(&remote, installed, 3, &plan);

    CHECK(plan.remove_count == 1);
    CHECK(!strcmp(plan.remove_ids[0], "obsolete"));

    CHECK(plan.install_count == 2);
    CHECK(!strcmp(remote.apps[plan.install_idx[0]].id, "update"));
    CHECK(!strcmp(remote.apps[plan.install_idx[1]].id, "added"));

    /* Up-to-date case -> zero work */
    muse_apps_entry_t synced[3];
    memset(synced, 0, sizeof(synced));
    strcpy(synced[0].id, "keep");
    strcpy(synced[0].sha256, SHA_A);
    strcpy(synced[1].id, "update");
    strcpy(synced[1].sha256, SHA_C);
    strcpy(synced[2].id, "added");
    strcpy(synced[2].sha256, SHA_B);

    muse_apps_sync_compute_diff(&remote, synced, 3, &plan);
    CHECK(plan.remove_count == 0);
    CHECK(plan.install_count == 0);
}

static void test_url_resolution(void)
{
    char out[256];
    CHECK(muse_apps_sync_resolve_url("https://portal.example.com/api/sync",
                                     "https://cdn.example.com/app.wasm", out, sizeof(out)));
    CHECK(!strcmp(out, "https://cdn.example.com/app.wasm"));

    CHECK(muse_apps_sync_resolve_url("https://portal.example.com/api/sync?token=abc",
                                     "/api/apps/neon-dice.wasm", out, sizeof(out)));
    CHECK(!strcmp(out, "https://portal.example.com/api/apps/neon-dice.wasm"));

    CHECK(!muse_apps_sync_resolve_url("https://portal.example.com/api/sync",
                                      "relative/no-slash.wasm", out, sizeof(out)));
}

int main(void)
{
    test_parse_valid();
    test_parse_invalid();
    test_diff_logic();
    test_url_resolution();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("ok\n");
    return 0;
}
