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

#include "muse_ble_hid.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "capabilities_registry.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/ble_uuid.h"
#include "muse_ble.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "nimble/nimble_port.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "muse_ble_hid";

void ble_store_config_init(void);

#define UUID_DIS_SERVICE       0x180Au
#define UUID_PNP_ID            0x2A50u
#define UUID_BAS_SERVICE       0x180Fu
#define UUID_BATTERY_LEVEL     0x2A19u

#define UUID_HID_SERVICE       0x1812u
#define UUID_HID_INFORMATION   0x2A4Au
#define UUID_REPORT_MAP        0x2A4Bu
#define UUID_HID_CONTROL_POINT 0x2A4Cu
#define UUID_REPORT            0x2A4Du
#define UUID_PROTOCOL_MODE     0x2A4Eu
#define UUID_REPORT_REFERENCE  0x2908u

#define REPORT_ID_CONSUMER     1u
#define REPORT_TYPE_INPUT      1u
#define CONSUMER_REPORT_LEN    2u

#define DEFAULT_HOLD_MS        45u
#define MIN_HOLD_MS            20u
#define MAX_HOLD_MS            2000u

/*
 * Consumer Control HID Report Map (Usage Page 0x0C, Usage 0x01).
 * One 16-bit array usage (0x0000..0x03FF) under Report ID 1:
 *   - 0x00E9 Volume Up   (universal iOS & Android native Camera shutter)
 *   - 0x00EA Volume Down (alt shutter / volume down)
 *   - 0x00CD Play/Pause, 0x00B5 Next, 0x00B6 Prev, 0x00E2 Mute,
 *     0x0065 Snapshot, 0x0223 AC Home, 0x0224 AC Back
 * Intentionally omits any Keyboard collection so pairing with an iPhone
 * never suppresses the on-screen touch keyboard.
 */
static const uint8_t s_report_map[] = {
    0x05, 0x0C,       /* Usage Page (Consumer) */
    0x09, 0x01,       /* Usage (Consumer Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, REPORT_ID_CONSUMER,
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xFF, 0x03, /*   Logical Maximum (0x03FF) */
    0x19, 0x00,       /*   Usage Minimum (0) */
    0x2A, 0xFF, 0x03, /*   Usage Maximum (0x03FF) */
    0x75, 0x10,       /*   Report Size (16) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x00,       /*   Input (Data, Array, Absolute) */
    0xC0,             /* End Collection */
};

typedef struct {
    uint8_t id;
    uint8_t type;
} report_ref_t;

static const report_ref_t s_consumer_ref = { REPORT_ID_CONSUMER, REPORT_TYPE_INPUT };

static muse_ble_hid_hooks_t s_hooks;

static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_report_handle;
static uint8_t s_protocol_mode = 1; /* Report Protocol */
static uint8_t s_last_report[CONSUMER_REPORT_LEN];

static atomic_bool s_enabled;
static atomic_bool s_visible;
static atomic_bool s_connected;
static atomic_bool s_encrypted;
static atomic_bool s_bonded;
static atomic_bool s_subscribed;
static atomic_bool s_key_busy;

/* Pending report queued for the NimBLE host task. */
static portMUX_TYPE s_tx_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_tx_buf[CONSUMER_REPORT_LEN];
static bool s_tx_pending;

static struct ble_npl_event s_vis_ev;
static struct ble_npl_event s_tx_ev;
static bool s_ev_ready;
static esp_timer_handle_t s_release_timer;
static bool s_host_configured;
static ble_store_status_fn *s_prev_store_status;

static const capability_t s_ble_hid_cap;

enum {
    HID_EV_CONNECTED = 0,
    HID_EV_DISCONNECTED = 1,
    HID_EV_READY = 2,
    HID_EV_PASSKEY = 3,
};

const uint8_t *muse_ble_hid_report_map(uint32_t *out_len)
{
    if (out_len) {
        *out_len = (uint32_t)sizeof(s_report_map);
    }
    return s_report_map;
}

void muse_ble_hid_set_hooks(const muse_ble_hid_hooks_t *hooks)
{
    if (hooks) {
        s_hooks = *hooks;
    } else {
        memset(&s_hooks, 0, sizeof(s_hooks));
    }
}

/* ---- GATT access callbacks (NimBLE host task) ---- */

static int dis_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    /* Vendor ID Source: USB Implementers Forum (0x02), VID 0x02E5 (Espressif), PID 0x0001, Ver 0x0110. */
    static const uint8_t pnp_id[7] = { 0x02, 0xE5, 0x02, 0x01, 0x00, 0x10, 0x01 };
    return os_mbuf_append(ctxt->om, pnp_id, sizeof(pnp_id)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int bas_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    muse_power_t p = muse_state_power();
    uint8_t pct = (p.battery_pct >= 0 && p.battery_pct <= 100) ? (uint8_t)p.battery_pct : 100u;
    return os_mbuf_append(ctxt->om, &pct, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int ref_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_DSC) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    const report_ref_t *r = arg;
    uint8_t v[2] = { r->id, r->type };
    return os_mbuf_append(ctxt->om, v, sizeof(v)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int report_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    return os_mbuf_append(ctxt->om, s_last_report, sizeof(s_last_report)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int hid_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    uint16_t uuid = ble_uuid_u16(ctxt->chr->uuid);
    switch (uuid) {
    case UUID_HID_INFORMATION: {
        /* bcdHID 1.11, country 0, Normally Connectable (0x02). */
        static const uint8_t info[4] = { 0x11, 0x01, 0x00, 0x02 };
        return os_mbuf_append(ctxt->om, info, sizeof(info)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    case UUID_REPORT_MAP:
        return os_mbuf_append(ctxt->om, s_report_map, sizeof(s_report_map)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    case UUID_HID_CONTROL_POINT:
        return 0;
    case UUID_PROTOCOL_MODE:
        if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
            return os_mbuf_append(ctxt->om, &s_protocol_mode, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        return 0;
    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

static const struct ble_gatt_svc_def s_hid_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_DIS_SERVICE),
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = BLE_UUID16_DECLARE(UUID_PNP_ID),
                .access_cb = dis_access,
                .flags = BLE_GATT_CHR_F_READ,
            },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_BAS_SERVICE),
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = BLE_UUID16_DECLARE(UUID_BATTERY_LEVEL),
                .access_cb = bas_access,
                .flags = BLE_GATT_CHR_F_READ,
            },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_HID_SERVICE),
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = BLE_UUID16_DECLARE(UUID_HID_INFORMATION),
                .access_cb = hid_access,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_REPORT_MAP),
                .access_cb = hid_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC,
            },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_HID_CONTROL_POINT),
                .access_cb = hid_access,
                .flags = BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_PROTOCOL_MODE),
                .access_cb = hid_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_REPORT),
                .access_cb = report_access,
                .arg = (void *)&s_consumer_ref,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_report_handle,
                .descriptors = (struct ble_gatt_dsc_def[]){
                    {
                        .uuid = BLE_UUID16_DECLARE(UUID_REPORT_REFERENCE),
                        .att_flags = BLE_ATT_F_READ,
                        .access_cb = ref_access,
                        .arg = (void *)&s_consumer_ref,
                    },
                    { 0 },
                },
            },
            { 0 },
        },
    },
    { 0 },
};

const struct ble_gatt_svc_def *muse_ble_hid_services(void)
{
    return s_hid_svcs;
}

/* ---- Visibility & TX on the NimBLE host task ---- */

static bool apply_visibility(void)
{
    uint16_t svc = 0;
    if (ble_gatts_find_svc(BLE_UUID16_DECLARE(UUID_HID_SERVICE), &svc) != 0) {
        return false;
    }
    bool vis = atomic_load(&s_visible);
    return ble_gatts_svc_set_visibility(svc, vis ? 1 : 0) == 0;
}

static void visibility_event(struct ble_npl_event *ev)
{
    (void)ev;
    if (apply_visibility() && s_conn != BLE_HS_CONN_HANDLE_NONE) {
        ble_svc_gatt_changed(0x0001, 0xFFFF);
    }
}

static void tx_event(struct ble_npl_event *ev)
{
    (void)ev;
    uint8_t buf[CONSUMER_REPORT_LEN];
    bool send = false;
    taskENTER_CRITICAL(&s_tx_lock);
    if (s_tx_pending) {
        memcpy(buf, s_tx_buf, sizeof(buf));
        s_tx_pending = false;
        send = true;
    }
    taskEXIT_CRITICAL(&s_tx_lock);
    if (!send || !muse_ble_hid_ready() || s_conn == BLE_HS_CONN_HANDLE_NONE || !s_report_handle) {
        return;
    }
    memcpy(s_last_report, buf, sizeof(buf));
    struct os_mbuf *om = ble_hs_mbuf_from_flat(buf, sizeof(buf));
    if (!om) {
        ESP_LOGW(TAG, "HID notify: out of mbufs");
        return;
    }
    int rc = ble_gatts_notify_custom(s_conn, s_report_handle, om);
    if (rc != 0) {
        ESP_LOGW(TAG, "HID notify failed: rc=%d", rc);
    }
}

static void queue_report(uint8_t lo, uint8_t hi)
{
    taskENTER_CRITICAL(&s_tx_lock);
    s_tx_buf[0] = lo;
    s_tx_buf[1] = hi;
    s_tx_pending = true;
    taskEXIT_CRITICAL(&s_tx_lock);
    if (s_ev_ready) {
        ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_tx_ev);
    }
}

static void on_release_timer(void *arg)
{
    (void)arg;
    if (muse_ble_hid_ready()) {
        queue_report(0, 0);
    }
    atomic_store(&s_key_busy, false);
}

/*
 * Guard against IDF v6.0.x NimBLE's BLE_STORE_OBJ_TYPE_PEER_ADDR overflow
 * (same fix as components/muse_gadget_ble/mg_hogp.c): when peer-address
 * records fill up, refuse only that record instead of letting status_rr evict
 * the newly bonded phone.
 */
static int store_status(struct ble_store_status_event *ev, void *arg)
{
    if (ev->event_code == BLE_STORE_EVENT_OVERFLOW && ev->overflow.obj_type == BLE_STORE_OBJ_TYPE_PEER_ADDR) {
        ESP_LOGW(TAG, "bond store: peer address table full; keeping bond without address record");
        return BLE_HS_ESTORE_CAP;
    }
    if (s_prev_store_status && s_prev_store_status != store_status) {
        return s_prev_store_status(ev, arg);
    }
    return ble_store_util_status_rr(ev, arg);
}

void muse_ble_hid_configure_host(void)
{
    if (s_host_configured) {
        return;
    }
    s_host_configured = true;
    ble_npl_event_init(&s_vis_ev, visibility_event, NULL);
    ble_npl_event_init(&s_tx_ev, tx_event, NULL);
    s_ev_ready = true;
    if (!s_release_timer) {
        const esp_timer_create_args_t args = {
            .callback = on_release_timer,
            .name = "ble_hid_rel",
        };
        if (esp_timer_create(&args, &s_release_timer) != ESP_OK) {
            s_release_timer = NULL;
        }
    }

    /* Preserve muse_ble's MITM/passkey configuration if already set; ensure
     * bonding + IRK distribution so iOS/Android reconnect cleanly across reboots. */
    if (!ble_hs_cfg.sm_mitm) {
        ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    }
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist |= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist |= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    if (!ble_hs_cfg.store_read_cb) {
        ble_store_config_init();
    }
    s_prev_store_status = ble_hs_cfg.store_status_cb;
    ble_hs_cfg.store_status_cb = store_status;

    ESP_LOGI(TAG, "HID remote ready (Consumer Control, %u-byte report map)", (unsigned)sizeof(s_report_map));
}

int muse_ble_hid_gap_event(struct ble_gap_event *ev)
{
    bool was_ready = muse_ble_hid_ready();
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
            atomic_store(&s_connected, true);
            atomic_store(&s_encrypted, false);
            atomic_store(&s_bonded, false);
            atomic_store(&s_subscribed, false);
            atomic_store(&s_key_busy, false);
            memset(s_last_report, 0, sizeof(s_last_report));
            apply_visibility();
            if (atomic_load(&s_enabled)) {
                capabilities_registry_event(&s_ble_hid_cap, HID_EV_CONNECTED);
            }
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (s_release_timer) {
            esp_timer_stop(s_release_timer);
        }
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        atomic_store(&s_connected, false);
        atomic_store(&s_encrypted, false);
        atomic_store(&s_bonded, false);
        atomic_store(&s_subscribed, false);
        atomic_store(&s_key_busy, false);
        memset(s_last_report, 0, sizeof(s_last_report));
        taskENTER_CRITICAL(&s_tx_lock);
        s_tx_pending = false;
        taskEXIT_CRITICAL(&s_tx_lock);
        if (atomic_load(&s_enabled)) {
            capabilities_registry_event(&s_ble_hid_cap, HID_EV_DISCONNECTED);
        }
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (ev->enc_change.status == 0) {
            struct ble_gap_conn_desc d;
            if (ble_gap_conn_find(ev->enc_change.conn_handle, &d) == 0) {
                atomic_store(&s_encrypted, d.sec_state.encrypted);
                atomic_store(&s_bonded, d.sec_state.bonded);
            }
        } else if (ev->enc_change.status == BLE_HS_ENOENT) {
            ESP_LOGW(TAG, "phone holds a stale bond; forget this device in phone Bluetooth settings");
        }
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (s_report_handle && ev->subscribe.attr_handle == s_report_handle) {
            atomic_store(&s_subscribed, ev->subscribe.cur_notify != 0);
            ESP_LOGI(TAG, "HID host %s consumer report", ev->subscribe.cur_notify ? "subscribed to" : "left");
        }
        break;
    default:
        break;
    }

    if (!was_ready && muse_ble_hid_ready()) {
        capabilities_registry_event(&s_ble_hid_cap, HID_EV_READY);
    }
    return 0;
}

void muse_ble_hid_on_passkey(uint32_t passkey)
{
    if (passkey && atomic_load(&s_enabled)) {
        capabilities_registry_event(&s_ble_hid_cap, HID_EV_PASSKEY);
    }
}

bool muse_ble_hid_wants_advertising(void)
{
    return atomic_load(&s_enabled);
}

uint16_t muse_ble_hid_adv_uuid16(void)
{
    return atomic_load(&s_enabled) ? UUID_HID_SERVICE : 0;
}

uint16_t muse_ble_hid_adv_appearance(void)
{
    return atomic_load(&s_enabled) ? MUSE_BLE_HID_APPEARANCE_REMOTE : 0;
}

bool muse_ble_hid_active(void)
{
    return atomic_load(&s_enabled) || atomic_load(&s_subscribed);
}

bool muse_ble_hid_ready(void)
{
    return atomic_load(&s_enabled) && atomic_load(&s_visible) && atomic_load(&s_connected) &&
           atomic_load(&s_encrypted) && atomic_load(&s_subscribed);
}

void muse_ble_hid_set_enabled(bool enabled)
{
    bool prev = atomic_exchange(&s_enabled, enabled);
    if (prev == enabled) {
        return;
    }
    if (enabled) {
        atomic_store(&s_visible, true);
        if (s_ev_ready) {
            ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_vis_ev);
        }
        if (s_hooks.adv_fast) {
            s_hooks.adv_fast("ble_hid");
        }
        if (s_hooks.refresh_advertising) {
            s_hooks.refresh_advertising();
        }
        muse_ble_apply();
        ESP_LOGI(TAG, "HID remote enabled");
    } else {
        if (s_release_timer) {
            esp_timer_stop(s_release_timer);
        }
        bool was_sub = atomic_load(&s_subscribed);
        if (was_sub && atomic_exchange(&s_key_busy, false)) {
            queue_report(0, 0);
        }
        atomic_store(&s_visible, false);
        if (s_ev_ready) {
            ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_vis_ev);
        }
        /* Release the BLE link if a phone was using HID while Phone Setup is off. */
        if (was_sub && !muse_settings_ble_on() && s_hooks.disconnect_client) {
            s_hooks.disconnect_client();
        }
        if (s_hooks.refresh_advertising) {
            s_hooks.refresh_advertising();
        }
        muse_ble_apply();
        ESP_LOGI(TAG, "HID remote disabled");
    }
}

int muse_ble_hid_send_key(uint16_t usage, uint32_t hold_ms)
{
    if (usage == 0 || usage > MUSE_BLE_HID_USAGE_MAX) {
        return -1;
    }
    if (!muse_ble_hid_ready()) {
        return CAPABILITY_BUSY;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_key_busy, &expected, true)) {
        return CAPABILITY_BUSY;
    }
    if (hold_ms == 0) {
        hold_ms = DEFAULT_HOLD_MS;
    } else if (hold_ms < MIN_HOLD_MS) {
        hold_ms = MIN_HOLD_MS;
    } else if (hold_ms > MAX_HOLD_MS) {
        hold_ms = MAX_HOLD_MS;
    }

    queue_report((uint8_t)(usage & 0xFFu), (uint8_t)(usage >> 8));
    if (s_release_timer) {
        esp_timer_stop(s_release_timer);
        if (esp_timer_start_once(s_release_timer, (uint64_t)hold_ms * 1000ULL) != ESP_OK) {
            queue_report(0, 0);
            atomic_store(&s_key_busy, false);
        }
    } else {
        queue_report(0, 0);
        atomic_store(&s_key_busy, false);
    }
    return 0;
}

/* ---- Capabilities registry device ("ble_hid") ---- */

static int count_bonds(void)
{
    if (!s_host_configured) {
        return 0;
    }
    ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
    int bonds = 0;
    if (ble_store_util_bonded_peers(peers, &bonds, MYNEWT_VAL(BLE_STORE_MAX_BONDS)) != 0) {
        return 0;
    }
    return bonds;
}

static const capability_field_t s_hid_fields[] = {
    { "enabled", "", 0, 1 },
    { "connected", "", 0, 1 },
    { "bonded", "", 0, 1 },
    { "ready", "", 0, 1 },
    { "passkey", "", 0, 999999 },
    { "bonds", "", 0, 16 },
};

static const capability_field_t s_key_params[] = {
    { "usage", "", 1, MUSE_BLE_HID_USAGE_MAX },
    { "hold_ms", "ms", 0, MAX_HOLD_MS },
};

static const capability_field_t s_shutter_params[] = {
    { "hold_ms", "ms", 0, MAX_HOLD_MS },
};

static const capability_action_t s_hid_actions[] = {
    { "key", "Press and release a Consumer Control HID usage (e.g. 233=Volume Up).", s_key_params, 2, false },
    { "shutter", "Trigger phone camera shutter (Consumer Volume Up, 0x00E9).", s_shutter_params, 1, false },
    { "enable", "Enable HID service and advertise as a Bluetooth remote.", NULL, 0, false },
    { "disable", "Disable HID service and stop remote advertising.", NULL, 0, false },
    { "forget_bonds", "Erase stored Bluetooth pairings so a new phone can pair.", NULL, 0, false },
};

static const char *const s_hid_events[] = {
    [HID_EV_CONNECTED] = "connected",
    [HID_EV_DISCONNECTED] = "disconnected",
    [HID_EV_READY] = "ready",
    [HID_EV_PASSKEY] = "passkey",
};

static int hid_cap_read(const capability_t *dev, float *values)
{
    (void)dev;
    muse_ble_status_t ble = { 0 };
    muse_ble_status(&ble);
    values[0] = atomic_load(&s_enabled) ? 1.0f : 0.0f;
    values[1] = atomic_load(&s_connected) ? 1.0f : 0.0f;
    values[2] = atomic_load(&s_bonded) ? 1.0f : 0.0f;
    values[3] = muse_ble_hid_ready() ? 1.0f : 0.0f;
    values[4] = (float)ble.passkey;
    values[5] = (float)count_bonds();
    return 6;
}

static int hid_cap_start(const capability_t *dev, int rate_hz)
{
    (void)dev;
    (void)rate_hz;
    muse_ble_hid_set_enabled(true);
    return 0;
}

static void hid_cap_stop(const capability_t *dev)
{
    (void)dev;
    muse_ble_hid_set_enabled(false);
}

static int hid_cap_call(const capability_t *dev, int action, const float *params, int n_params, const char *text)
{
    (void)dev;
    (void)text;
    switch (action) {
    case 0: /* key(usage [, hold_ms]) */
        if (n_params < 1) {
            return -1;
        }
        return muse_ble_hid_send_key((uint16_t)params[0], n_params > 1 ? (uint32_t)params[1] : 0u);
    case 1: /* shutter([hold_ms]) */
        return muse_ble_hid_send_key(MUSE_BLE_HID_USAGE_VOLUME_UP, n_params > 0 ? (uint32_t)params[0] : 0u);
    case 2: /* enable */
        muse_ble_hid_set_enabled(true);
        return 0;
    case 3: /* disable */
        muse_ble_hid_set_enabled(false);
        return 0;
    case 4: /* forget_bonds */
        if (s_hooks.disconnect_client) {
            s_hooks.disconnect_client();
        }
        return (s_hooks.forget_bonds && s_hooks.forget_bonds()) ? 0 : -1;
    default:
        return -1;
    }
}

static const capability_t s_ble_hid_cap = {
    .name = "ble_hid",
    .desc = "Bluetooth LE HID remote control (Consumer Control camera shutter and media keys).",
    .fields = s_hid_fields,
    .n_fields = sizeof(s_hid_fields) / sizeof(s_hid_fields[0]),
    .rate = 0,
    .actions = s_hid_actions,
    .n_actions = sizeof(s_hid_actions) / sizeof(s_hid_actions[0]),
    .events = s_hid_events,
    .n_events = sizeof(s_hid_events) / sizeof(s_hid_events[0]),
    .read = hid_cap_read,
    .start = hid_cap_start,
    .stop = hid_cap_stop,
    .call = hid_cap_call,
};

void muse_ble_hid_register_capability(void)
{
    capabilities_registry_register(&s_ble_hid_cap);
}
