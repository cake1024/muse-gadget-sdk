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
 * BLE HID over GATT (HOGP, service 0x1812) remote control for Muse apps.
 *
 * Exposes a Consumer Control HID input report (Usage Page 0x0C, 16-bit usage
 * 0x0000..0x03FF) so the gadget can act as a Bluetooth camera shutter (Volume
 * Up 0x00E9 on iOS and Android) or media/remote controller without adding a
 * Keyboard collection that would suppress iOS's on-screen keyboard.
 *
 * The HID service stays hidden and unadvertised until an app opens or enables
 * the "ble_hid" capability, so normal Muse phone setup and Link pairing behave
 * identically to stock firmware.
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ble_gatt_svc_def;
struct ble_gap_event;

/* Standard Consumer Control usages (HID Usage Page 0x0C). */
#define MUSE_BLE_HID_USAGE_SNAPSHOT   0x0065u
#define MUSE_BLE_HID_USAGE_NEXT_TRACK 0x00B5u
#define MUSE_BLE_HID_USAGE_PREV_TRACK 0x00B6u
#define MUSE_BLE_HID_USAGE_STOP       0x00B7u
#define MUSE_BLE_HID_USAGE_PLAY_PAUSE 0x00CDu
#define MUSE_BLE_HID_USAGE_MUTE       0x00E2u
#define MUSE_BLE_HID_USAGE_VOLUME_UP  0x00E9u /* universal iOS/Android camera shutter */
#define MUSE_BLE_HID_USAGE_VOLUME_DN  0x00EAu
#define MUSE_BLE_HID_USAGE_AC_HOME    0x0223u
#define MUSE_BLE_HID_USAGE_AC_BACK    0x0224u
#define MUSE_BLE_HID_USAGE_MAX        0x03FFu

#define MUSE_BLE_HID_APPEARANCE_REMOTE 0x0180u /* Generic Remote Control */

typedef struct {
    void (*refresh_advertising)(void);
    void (*adv_fast)(const char *why);
    void (*disconnect_client)(void);
    bool (*forget_bonds)(void);
} muse_ble_hid_hooks_t;

/* Wired by main/muse_glue.c before ble_server_start(). */
void muse_ble_hid_set_hooks(const muse_ble_hid_hooks_t *hooks);

/* Hooks for ble_server_set_companion(), registered after muse_ble. */
const struct ble_gatt_svc_def *muse_ble_hid_services(void);
void muse_ble_hid_configure_host(void);
int muse_ble_hid_gap_event(struct ble_gap_event *ev);
bool muse_ble_hid_wants_advertising(void);
uint16_t muse_ble_hid_adv_uuid16(void);
uint16_t muse_ble_hid_adv_appearance(void);

/* Called by muse_ble.c when a 6-digit pairing passkey is shown. */
void muse_ble_hid_on_passkey(uint32_t passkey);

/* True while HID remote mode is enabled or a phone is subscribed to HID. */
bool muse_ble_hid_active(void);

/* Enable/disable HID service visibility and advertising. */
void muse_ble_hid_set_enabled(bool enabled);

/* True when enabled, connected, encrypted, and the host subscribed to reports. */
bool muse_ble_hid_ready(void);

/* Non-blocking press + timed release (hold_ms == 0 uses default 45 ms).
 * Returns 0 on success, -2 (CAPABILITY_BUSY) if not ready or busy, -1 on bad arg. */
int muse_ble_hid_send_key(uint16_t usage, uint32_t hold_ms);

/* Registers the "ble_hid" device in components/capabilities_registry. */
void muse_ble_hid_register_capability(void);

/* Read-only access to the Consumer Control HID Report Map (for tests). */
const uint8_t *muse_ble_hid_report_map(uint32_t *out_len);

#ifdef __cplusplus
}
#endif
