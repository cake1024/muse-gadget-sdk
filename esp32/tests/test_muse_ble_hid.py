# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Host unit tests for components/muse/muse_ble_hid.c (BLE HID camera/media remote)."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

FAKE_HEADERS = {
    "esp_err.h": """
#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
""",
    "esp_log.h": """
#pragma once
#define ESP_LOGI(tag, fmt, ...) ((void)(tag))
#define ESP_LOGW(tag, fmt, ...) ((void)(tag))
#define ESP_LOGE(tag, fmt, ...) ((void)(tag))
#define ESP_LOGD(tag, fmt, ...) ((void)(tag))
""",
    "esp_timer.h": """
#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef struct fake_timer *esp_timer_handle_t;
typedef void (*esp_timer_cb_t)(void *arg);
typedef struct {
    esp_timer_cb_t callback;
    void *arg;
    const char *name;
} esp_timer_create_args_t;
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out);
esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us);
esp_err_t esp_timer_stop(esp_timer_handle_t timer);
""",
    "freertos/FreeRTOS.h": """
#pragma once
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define taskENTER_CRITICAL(mux) ((void)(mux))
#define taskEXIT_CRITICAL(mux) ((void)(mux))
""",
    "nimble/nimble_port.h": """
#pragma once
struct ble_npl_event {
    void (*fn)(struct ble_npl_event *ev);
    void *arg;
};
struct ble_npl_eventq { int dummy; };
void ble_npl_event_init(struct ble_npl_event *ev, void (*fn)(struct ble_npl_event *), void *arg);
struct ble_npl_eventq *nimble_port_get_dflt_eventq(void);
void ble_npl_eventq_put(struct ble_npl_eventq *evq, struct ble_npl_event *ev);
""",
    "host/ble_uuid.h": """
#pragma once
#include <stdint.h>
typedef struct { uint8_t type; } ble_uuid_t;
typedef struct { ble_uuid_t u; uint16_t value; } ble_uuid16_t;
#define BLE_UUID_TYPE_16 16
#define BLE_UUID16_DECLARE(uuid16) ((const ble_uuid_t *)&((const ble_uuid16_t){ .u = { BLE_UUID_TYPE_16 }, .value = (uuid16) }))
static inline uint16_t ble_uuid_u16(const ble_uuid_t *u) {
    return ((const ble_uuid16_t *)u)->value;
}
""",
    "host/ble_hs.h": """
#pragma once
#include <stdint.h>
#include <stddef.h>
#define BLE_HS_CONN_HANDLE_NONE 0xFFFFu
#define BLE_HS_ENOENT 5
#define BLE_HS_ESTORE_CAP 9
#define BLE_ATT_ERR_UNLIKELY 0x0E
#define BLE_ATT_ERR_INSUFFICIENT_RES 0x11
#define BLE_SM_IO_CAP_DISP_ONLY 0
#define BLE_SM_IO_CAP_NO_IO 3
#define BLE_SM_PAIR_KEY_DIST_ENC 0x01
#define BLE_SM_PAIR_KEY_DIST_ID  0x02
#define MYNEWT_VAL_BLE_STORE_MAX_BONDS 4
#define MYNEWT_VAL(x) MYNEWT_VAL_##x

struct os_mbuf {
    uint8_t data[256];
    uint16_t len;
};
int os_mbuf_append(struct os_mbuf *om, const void *data, uint16_t len);
struct os_mbuf *ble_hs_mbuf_from_flat(const void *buf, uint16_t len);

struct ble_store_status_event {
    int event_code;
    struct { int obj_type; } overflow;
};
#define BLE_STORE_EVENT_OVERFLOW 1
#define BLE_STORE_OBJ_TYPE_PEER_ADDR 5
typedef int ble_store_status_fn(struct ble_store_status_event *ev, void *arg);

struct ble_hs_cfg_t {
    uint8_t sm_io_cap;
    uint8_t sm_bonding;
    uint8_t sm_mitm;
    uint8_t sm_sc;
    uint8_t sm_our_key_dist;
    uint8_t sm_their_key_dist;
    void *store_read_cb;
    ble_store_status_fn *store_status_cb;
};
extern struct ble_hs_cfg_t ble_hs_cfg;
int ble_store_util_status_rr(struct ble_store_status_event *ev, void *arg);
""",
    "host/ble_store.h": """
#pragma once
#include <stdint.h>
typedef struct { uint8_t type; uint8_t val[6]; } ble_addr_t;
int ble_store_util_bonded_peers(ble_addr_t *out_peer_id_addrs, int *out_num_peers, int max_peers);
""",
    "host/ble_gatt.h": """
#pragma once
#include <stdint.h>
#include "host/ble_uuid.h"
#include "host/ble_hs.h"
#define BLE_GATT_SVC_TYPE_PRIMARY 1
#define BLE_GATT_CHR_F_READ         0x0002
#define BLE_GATT_CHR_F_WRITE_NO_RSP 0x0004
#define BLE_GATT_CHR_F_NOTIFY       0x0010
#define BLE_GATT_CHR_F_READ_ENC     0x0200
#define BLE_ATT_F_READ              0x0001
#define BLE_GATT_ACCESS_OP_READ_CHR 0
#define BLE_GATT_ACCESS_OP_READ_DSC 2

struct ble_gatt_chr_def;
struct ble_gatt_dsc_def;
struct ble_gatt_access_ctxt {
    uint8_t op;
    struct os_mbuf *om;
    const struct ble_gatt_chr_def *chr;
};
typedef int ble_gatt_access_fn(uint16_t conn_handle, uint16_t attr_handle,
                               struct ble_gatt_access_ctxt *ctxt, void *arg);
struct ble_gatt_dsc_def {
    const ble_uuid_t *uuid;
    uint8_t att_flags;
    ble_gatt_access_fn *access_cb;
    void *arg;
};
struct ble_gatt_chr_def {
    const ble_uuid_t *uuid;
    ble_gatt_access_fn *access_cb;
    void *arg;
    struct ble_gatt_dsc_def *descriptors;
    uint16_t flags;
    uint16_t *val_handle;
};
struct ble_gatt_svc_def {
    uint8_t type;
    const ble_uuid_t *uuid;
    struct ble_gatt_chr_def *characteristics;
};
int ble_gatts_find_svc(const ble_uuid_t *uuid, uint16_t *out_handle);
int ble_gatts_svc_set_visibility(uint16_t handle, uint8_t visible);
int ble_gatts_notify_custom(uint16_t conn_handle, uint16_t att_handle, struct os_mbuf *om);
""",
    "host/ble_gap.h": """
#pragma once
#include <stdint.h>
#define BLE_GAP_EVENT_CONNECT    0
#define BLE_GAP_EVENT_DISCONNECT 1
#define BLE_GAP_EVENT_ENC_CHANGE 10
#define BLE_GAP_EVENT_SUBSCRIBE  12
struct ble_gap_sec_state {
    unsigned encrypted : 1;
    unsigned authenticated : 1;
    unsigned bonded : 1;
};
struct ble_gap_conn_desc {
    struct ble_gap_sec_state sec_state;
};
struct ble_gap_event {
    uint8_t type;
    union {
        struct { int status; uint16_t conn_handle; } connect;
        struct { int reason; } disconnect;
        struct { int status; uint16_t conn_handle; } enc_change;
        struct { uint16_t attr_handle; uint8_t cur_notify; } subscribe;
    };
};
int ble_gap_conn_find(uint16_t handle, struct ble_gap_conn_desc *out_desc);
""",
    "sdkconfig.h": """
#pragma once
#define CONFIG_MUSE_BLE_HID 1
""",
    "services/gap/ble_svc_gap.h": "#pragma once\n",
    "services/gatt/ble_svc_gatt.h": """
#pragma once
#include <stdint.h>
void ble_svc_gatt_changed(uint16_t start_handle, uint16_t end_handle);
""",
    "muse_line_origin.h": "#pragma once\ntypedef int muse_line_origin_t;\n",
}

HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capabilities_registry.h"
#include "esp_timer.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "muse_ble.h"
#include "muse_ble_hid.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "nimble/nimble_port.h"
#include "services/gatt/ble_svc_gatt.h"

/* ---- Fakes ---- */

struct ble_hs_cfg_t ble_hs_cfg;
static int g_store_rr_calls;
static int g_store_config_init_calls;
static int g_hid_visible = -1;
static int g_gatt_changed_calls;
static int g_refresh_adv_calls;
static int g_adv_fast_calls;
static int g_disconnect_calls;
static int g_forget_bonds_calls;
static bool g_phone_setup_on;
static uint32_t g_passkey;
static int g_bond_count;
static bool g_conn_encrypted;
static bool g_conn_bonded;
static int g_battery_pct = 84;

typedef struct {
    uint16_t conn;
    uint16_t handle;
    uint8_t data[16];
    uint16_t len;
} notify_rec_t;

static notify_rec_t g_notifies[32];
static int g_notify_count;

static int g_events[32];
static int g_event_count;

struct fake_timer {
    esp_timer_cb_t cb;
    void *arg;
    bool armed;
    uint64_t timeout_us;
};
static struct fake_timer g_timer;

static struct ble_npl_eventq g_evq;
static struct ble_npl_event *g_pending_evs[32];
static int g_pending_ev_count;

void ble_npl_event_init(struct ble_npl_event *ev, void (*fn)(struct ble_npl_event *), void *arg) {
    ev->fn = fn;
    ev->arg = arg;
}
struct ble_npl_eventq *nimble_port_get_dflt_eventq(void) { return &g_evq; }
void ble_npl_eventq_put(struct ble_npl_eventq *evq, struct ble_npl_event *ev) {
    (void)evq;
    assert(g_pending_ev_count < 32);
    g_pending_evs[g_pending_ev_count++] = ev;
}
static void drain_nimble_events(void) {
    while (g_pending_ev_count > 0) {
        struct ble_npl_event *ev = g_pending_evs[0];
        memmove(&g_pending_evs[0], &g_pending_evs[1], (size_t)(--g_pending_ev_count) * sizeof(ev));
        ev->fn(ev);
    }
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out) {
    g_timer.cb = args->callback;
    g_timer.arg = args->arg;
    g_timer.armed = false;
    *out = &g_timer;
    return ESP_OK;
}
esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us) {
    timer->armed = true;
    timer->timeout_us = timeout_us;
    return ESP_OK;
}
esp_err_t esp_timer_stop(esp_timer_handle_t timer) {
    timer->armed = false;
    return ESP_OK;
}
static void fire_timer(void) {
    assert(g_timer.armed);
    g_timer.armed = false;
    g_timer.cb(g_timer.arg);
}

int os_mbuf_append(struct os_mbuf *om, const void *data, uint16_t len) {
    if (om->len + len > sizeof(om->data)) return -1;
    memcpy(om->data + om->len, data, len);
    om->len += len;
    return 0;
}
struct os_mbuf *ble_hs_mbuf_from_flat(const void *buf, uint16_t len) {
    struct os_mbuf *om = calloc(1, sizeof(*om));
    assert(om && len <= sizeof(om->data));
    memcpy(om->data, buf, len);
    om->len = len;
    return om;
}
void ble_store_config_init(void) {
    g_store_config_init_calls++;
    ble_hs_cfg.store_read_cb = (void *)0x1;
}
int ble_store_util_status_rr(struct ble_store_status_event *ev, void *arg) {
    (void)ev; (void)arg;
    g_store_rr_calls++;
    return 0;
}
int ble_store_util_bonded_peers(ble_addr_t *out, int *out_num, int max_peers) {
    (void)out;
    *out_num = g_bond_count < max_peers ? g_bond_count : max_peers;
    return 0;
}
int ble_gatts_find_svc(const ble_uuid_t *uuid, uint16_t *out_handle) {
    if (ble_uuid_u16(uuid) == 0x1812u) {
        *out_handle = 0x0040u;
        return 0;
    }
    return -1;
}
int ble_gatts_svc_set_visibility(uint16_t handle, uint8_t visible) {
    assert(handle == 0x0040u);
    g_hid_visible = visible;
    return 0;
}
void ble_svc_gatt_changed(uint16_t start_handle, uint16_t end_handle) {
    (void)start_handle; (void)end_handle;
    g_gatt_changed_calls++;
}
int ble_gatts_notify_custom(uint16_t conn_handle, uint16_t att_handle, struct os_mbuf *om) {
    assert(g_notify_count < 32);
    notify_rec_t *r = &g_notifies[g_notify_count++];
    r->conn = conn_handle;
    r->handle = att_handle;
    r->len = om->len;
    memcpy(r->data, om->data, om->len);
    free(om);
    return 0;
}
int ble_gap_conn_find(uint16_t handle, struct ble_gap_conn_desc *out_desc) {
    (void)handle;
    memset(out_desc, 0, sizeof(*out_desc));
    out_desc->sec_state.encrypted = g_conn_encrypted ? 1 : 0;
    out_desc->sec_state.bonded = g_conn_bonded ? 1 : 0;
    return 0;
}
bool muse_settings_ble_on(void) { return g_phone_setup_on; }
muse_power_t muse_state_power(void) {
    return (muse_power_t){ .battery_pct = g_battery_pct, .battery_mv = 4050, .charging = false, .usb = true };
}
void muse_ble_status(muse_ble_status_t *out) {
    memset(out, 0, sizeof(*out));
    out->passkey = g_passkey;
    snprintf(out->name, sizeof(out->name), "MuseGadget-TEST");
}

static void hook_refresh_adv(void) { g_refresh_adv_calls++; }
static void hook_adv_fast(const char *why) { (void)why; g_adv_fast_calls++; }
static void hook_disconnect(void) { g_disconnect_calls++; }
static bool hook_forget_bonds(void) { g_forget_bonds_calls++; g_bond_count = 0; return true; }

static void on_cap_event(const capability_t *dev, int ev) {
    (void)dev;
    assert(g_event_count < 32);
    g_events[g_event_count++] = ev;
}

int main(void) {
    /* 1. Report map sanity: Consumer Control (0x0C / 0x01), Report ID 1, no Keyboard (0x06). */
    uint32_t map_len = 0;
    const uint8_t *map = muse_ble_hid_report_map(&map_len);
    assert(map && map_len == 25);
    assert(map[0] == 0x05 && map[1] == 0x0C); /* Usage Page (Consumer) */
    assert(map[2] == 0x09 && map[3] == 0x01); /* Usage (Consumer Control) */
    assert(map[6] == 0x85 && map[7] == 0x01); /* Report ID (1) */
    for (uint32_t i = 0; i + 1 < map_len; i++) {
        assert(!(map[i] == 0x09 && map[i + 1] == 0x06)); /* No Keyboard collection */
    }

    /* 2. Services table: DIS (0x180A), BAS (0x180F), HID (0x1812) with val_handle on 0x2A4D. */
    const struct ble_gatt_svc_def *svcs = muse_ble_hid_services();
    assert(ble_uuid_u16(svcs[0].uuid) == 0x180Au);
    assert(ble_uuid_u16(svcs[1].uuid) == 0x180Fu);
    assert(ble_uuid_u16(svcs[2].uuid) == 0x1812u);
    assert(svcs[3].type == 0);
    /* Assign fake handle to the Report characteristic (0x2A4D) as NimBLE does at registration. */
    uint16_t report_val_handle = 0x0045u;
    const struct ble_gatt_chr_def *report_chr = NULL;
    for (int i = 0; svcs[2].characteristics[i].uuid; i++) {
        if (ble_uuid_u16(svcs[2].characteristics[i].uuid) == 0x2A4Du) {
            report_chr = &svcs[2].characteristics[i];
            *report_chr->val_handle = report_val_handle;
        }
    }
    assert(report_chr != NULL);

    /* Verify Battery Level GATT read returns our power percent (84%). */
    struct os_mbuf bas_om = {0};
    struct ble_gatt_access_ctxt bas_ctxt = { .op = BLE_GATT_ACCESS_OP_READ_CHR, .om = &bas_om, .chr = &svcs[1].characteristics[0] };
    assert(svcs[1].characteristics[0].access_cb(1, 1, &bas_ctxt, NULL) == 0);
    assert(bas_om.len == 1 && bas_om.data[0] == 84);

    /* 3. Host configuration preserves muse_ble MITM/passkey & guards PEER_ADDR overflow. */
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    const muse_ble_hid_hooks_t hooks = {
        .refresh_advertising = hook_refresh_adv,
        .adv_fast = hook_adv_fast,
        .disconnect_client = hook_disconnect,
        .forget_bonds = hook_forget_bonds,
    };
    muse_ble_hid_set_hooks(&hooks);
    muse_ble_hid_configure_host();
    assert(ble_hs_cfg.sm_mitm == 1);
    assert(ble_hs_cfg.sm_io_cap == BLE_SM_IO_CAP_DISP_ONLY);
    assert(ble_hs_cfg.sm_bonding == 1 && ble_hs_cfg.sm_sc == 1);
    assert((ble_hs_cfg.sm_our_key_dist & (BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID)) ==
           (BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID));

    struct ble_store_status_event ovf = { .event_code = BLE_STORE_EVENT_OVERFLOW, .overflow = { .obj_type = BLE_STORE_OBJ_TYPE_PEER_ADDR } };
    assert(ble_hs_cfg.store_status_cb(&ovf, NULL) == BLE_HS_ESTORE_CAP);
    assert(g_store_rr_calls == 0);
    ovf.overflow.obj_type = 1;
    assert(ble_hs_cfg.store_status_cb(&ovf, NULL) == 0);
    assert(g_store_rr_calls == 1);

    /* 4. Hidden and unadvertised by default. */
    assert(!muse_ble_hid_wants_advertising());
    assert(muse_ble_hid_adv_uuid16() == 0);
    assert(muse_ble_hid_adv_appearance() == 0);
    assert(!muse_ble_hid_active());
    assert(!muse_ble_hid_ready());

    /* 5. Register capability & open via capabilities_registry. */
    capabilities_registry_set_listener(NULL, on_cap_event);
    muse_ble_hid_register_capability();
    const capability_t *cap = capabilities_registry_find("ble_hid");
    assert(cap != NULL);
    assert(cap->n_fields == 6 && cap->n_actions == 5 && cap->n_events == 4);

    assert(cap->start(cap, 0) == 0);
    drain_nimble_events();
    assert(g_hid_visible == 1);
    assert(muse_ble_hid_wants_advertising());
    assert(muse_ble_hid_adv_uuid16() == 0x1812u);
    assert(muse_ble_hid_adv_appearance() == MUSE_BLE_HID_APPEARANCE_REMOTE);
    assert(g_refresh_adv_calls == 1 && g_adv_fast_calls == 1);

    /* Shutter before connection/subscription returns CAPABILITY_BUSY. */
    assert(cap->call(cap, 1, NULL, 0, NULL) == CAPABILITY_BUSY);

    /* 6. Phone connects -> shows passkey -> encrypts & bonds -> subscribes -> READY! */
    struct ble_gap_event ev = {0};
    ev.type = BLE_GAP_EVENT_CONNECT;
    ev.connect.status = 0;
    ev.connect.conn_handle = 7;
    muse_ble_hid_gap_event(&ev);
    assert(g_event_count == 1 && g_events[0] == 0); /* connected */

    g_passkey = 482910;
    muse_ble_hid_on_passkey(g_passkey);
    assert(g_event_count == 2 && g_events[1] == 3); /* passkey */

    float vals[8] = {0};
    assert(cap->read(cap, vals) == 6);
    assert(vals[0] == 1.0f && vals[1] == 1.0f && vals[2] == 0.0f && vals[3] == 0.0f && vals[4] == 482910.0f);

    g_passkey = 0;
    g_conn_encrypted = true;
    g_conn_bonded = true;
    g_bond_count = 1;
    ev.type = BLE_GAP_EVENT_ENC_CHANGE;
    ev.enc_change.status = 0;
    ev.enc_change.conn_handle = 7;
    muse_ble_hid_gap_event(&ev);
    assert(!muse_ble_hid_ready()); /* not subscribed yet */

    ev.type = BLE_GAP_EVENT_SUBSCRIBE;
    ev.subscribe.attr_handle = report_val_handle;
    ev.subscribe.cur_notify = 1;
    muse_ble_hid_gap_event(&ev);
    assert(muse_ble_hid_ready());
    assert(g_event_count == 3 && g_events[2] == 2); /* ready */

    assert(cap->read(cap, vals) == 6);
    assert(vals[2] == 1.0f && vals[3] == 1.0f && vals[4] == 0.0f && vals[5] == 1.0f);

    /* 7. Trigger camera shutter (Volume Up 0x00E9) and verify press + timed release! */
    assert(cap->call(cap, 1, NULL, 0, NULL) == 0);
    /* Second overlapping call while held returns CAPABILITY_BUSY. */
    assert(cap->call(cap, 1, NULL, 0, NULL) == CAPABILITY_BUSY);
    drain_nimble_events();
    assert(g_notify_count == 1);
    assert(g_notifies[0].conn == 7 && g_notifies[0].handle == report_val_handle);
    assert(g_notifies[0].len == 2 && g_notifies[0].data[0] == 0xE9 && g_notifies[0].data[1] == 0x00);
    assert(g_timer.armed && g_timer.timeout_us == 45000ULL);

    fire_timer();
    drain_nimble_events();
    assert(g_notify_count == 2);
    assert(g_notifies[1].len == 2 && g_notifies[1].data[0] == 0x00 && g_notifies[1].data[1] == 0x00);

    /* Custom key: Play/Pause (0x00CD) with 120 ms hold. */
    float play_params[2] = { 0x00CD, 120.0f };
    assert(cap->call(cap, 0, play_params, 2, NULL) == 0);
    drain_nimble_events();
    assert(g_notify_count == 3 && g_notifies[2].data[0] == 0xCD && g_notifies[2].data[1] == 0x00);
    assert(g_timer.armed && g_timer.timeout_us == 120000ULL);
    fire_timer();
    drain_nimble_events();
    assert(g_notify_count == 4 && g_notifies[3].data[0] == 0x00 && g_notifies[3].data[1] == 0x00);

    /* 8. Stop capability (app exit) hides HID, disconnects phone (since Phone Setup off), stops adv. */
    cap->stop(cap);
    drain_nimble_events();
    assert(g_hid_visible == 0);
    assert(!muse_ble_hid_wants_advertising());
    assert(g_disconnect_calls == 1);

    /* Forget bonds action calls hooks cleanly. */
    assert(cap->call(cap, 4, NULL, 0, NULL) == 0);
    assert(g_forget_bonds_calls == 1);

    printf("ALL MUSE_BLE_HID TESTS PASSED\n");
    return 0;
}
"""


class MuseBleHidTest(unittest.TestCase):
    def test_hid_service_and_capability(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for rel, content in FAKE_HEADERS.items():
                p = tmp / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(content)
            harness = tmp / "harness.c"
            harness.write_text(HARNESS)
            binary = tmp / "hid_test"
            cmd = [
                *shlex.split(os.environ.get("CC", "cc")),
                "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror", "-g",
                "-fsanitize=address,undefined",
                "-I", str(tmp),
                "-I", str(ROOT / "components/muse"),
                "-I", str(ROOT / "components/capabilities_registry/include"),
                str(ROOT / "components/muse/muse_ble_hid.c"),
                str(ROOT / "components/capabilities_registry/capabilities_registry.c"),
                str(harness),
                "-o", str(binary),
            ]
            res = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("ALL MUSE_BLE_HID TESTS PASSED", run.stdout)


if __name__ == "__main__":
    unittest.main()
