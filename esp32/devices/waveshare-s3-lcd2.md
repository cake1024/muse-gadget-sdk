<!--
Copyright (c) Meta Platforms, Inc. and affiliates.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# Waveshare ESP32-S3-Touch-LCD-2-C

The Waveshare ESP32-S3-Touch-LCD-2-C pairs an ESP32-S3R8 (16 MB flash, 8 MB
octal PSRAM) with a 2-inch 240×320 ST7789T3 IPS display, CST816D capacitive
touch, QMI8658C 6-axis IMU, and an OV5640 5 MP DVP camera. It has no onboard
microphone or speaker, and disables the home-network LAN tunnel
(`CONFIG_HOMEHUB_TUNNEL=n`) to focus on interactive Muse replies, option
pickers, camera capture, and animated custom avatars.

## Build and flash

Use ESP-IDF v6.0.3, then follow the SDK token and backup instructions in
[`../AGENTS.md`](../AGENTS.md). The USB console is the chip's native
USB-Serial/JTAG (`303a:1001`); that USB ID alone does not identify the model.

```sh
tools/muse/board.sh build lcd2
tools/muse/ports.py --list
tools/muse/board.sh flash lcd2 DEVICE_USB_SERIAL
```

The overlay is [`sdkconfig.muse-waveshare-s3-lcd2`](sdkconfig.muse-waveshare-s3-lcd2),
loaded after `sdkconfig.defaults` and `sdkconfig.muse`. The standard 16 MB Muse
partition table provides two 4 MB app slots.

## Hardware reference

The pin map and peripheral setup come from Waveshare's
[ESP32-S3-Touch-LCD-2 wiki](https://www.waveshare.com/wiki/ESP32-S3-Touch-LCD-2)
(`ESP32-S3-Touch-LCD-2-SchDoc.pdf` and `ESP32-S3-Touch-LCD-2-Demo.zip`).

| Peripheral | Pins / address / notes |
|---|---|
| LCD SPI2 (`ST7789T3` 240×320) | MOSI 38, SCLK 39, MISO 40, DC 42, CS 45, RST NC; `LCD_RGB_ELEMENT_ORDER_RGB` and `invert_color(true)` |
| Backlight PWM | GPIO 1, active high, `LEDC_TIMER_0` / `CH0` |
| Shared `I2C0` | SDA 48, SCL 47 |
| Touch (`CST816D`) | `I2C0` address `0x15`, polled (`int_gpio_num = NC`) |
| IMU (`QMI8658C`) | `I2C0` address `0x6B` (lift-to-wake motion gestures) |
| Camera (`OV5640` 8-bit DVP) | Dedicated `I2C1` (SIOD 21, SIOC 16), `PWDN` 17 (active high = sleep), `XCLK` 8 (`LEDC_TIMER_1` / `CH1`), `PCLK` 9, `VSYNC` 6, `HREF` 4, `D0–D7` = `12,13,15,11,14,10,7,2` |
| Battery sense | GPIO 5 (`ADC1_CH4`), 200K / 100K (3:1) resistor divider |
| BOOT button | GPIO 0, active low (pairing confirmation and deep-sleep wake) |
| Audio | None onboard |

### Hardware quirks

- **Keep camera I2C and LEDC separate from display/touch:** `OV5640` runs on
  `I2C_NUM_1` and uses `LEDC_TIMER_1`/`CH1` for `XCLK` so it does not collide
  with `I2C_NUM_0` (touch + IMU) or `LEDC_TIMER_0`/`CH0` (backlight PWM). When
  idle, `PWDN` (GPIO 17) holds the sensor in power-down.
- **Do not use touch INT (GPIO 46) for interrupts or deep-sleep wake:** GPIO 46
  is a strapping pin and is **not RTC-capable** on ESP32-S3. Poll touch over
  `I2C0` and wake from deep sleep with `BOOT` (GPIO 0).
- **240×320 layout:** Narrow-screen adjustments in
  [`muse_latest_reply.c`](../components/muse/muse_latest_reply.c) keep the
  swipe-right reply reader legible on 240×320.

## Memory budgets (critical)

Two runtime memory floors govern TLS stability and H.264 avatar video on this
board. Dropping below either fails silently or looks like a network outage.

### 1. Internal DMA RAM (`>= 48 KB` required)

- **Failure modes:**
  - With default `DRAW_BUF_LINES=40` and internal static buffers, free internal
    DMA RAM dropped to ~9 KB and `mbedtls_ssl_setup` failed with `-0x008D`
    (*"Can't reach Muse's server"*) even while Wi-Fi was connected.
  - [`muse_avatar_motion.c`](../components/muse/muse_avatar_motion.c) exits its
    H.264 decode loop whenever free internal DMA RAM (`MUSE_SIMD_CAPS`) drops
    below `48 KB`.
- **Required overlay + board tuning (`64–73 KB` DMA free at runtime):**
  - `DRAW_BUF_LINES 12` (11.5 KB internal DMA) in
    [`board_waveshare_s3_lcd2.c`](../components/muse/boards/board_waveshare_s3_lcd2.c)
  - `CONFIG_MUSE_STATIC_BUFFERS_IN_PSRAM=y`
  - `CONFIG_HOMEHUB_SETUP_TASKS_IN_PSRAM=y`
  - `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=1024`
  - `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=6`, `CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM=6`,
    `CONFIG_ESP_WIFI_RX_BA_WIN=12`

### 2. PSRAM headroom and `.mav` pack ceiling

- Although the `.mav` pack format allows up to 1 MiB,
  [`muse_avatar_motion.c`](../components/muse/muse_avatar_motion.c) enforces a
  PSRAM reserve (`RESERVE = 1024 KB`) plus decoder headroom (`384 KB`, relaxed
  from `768 KB` so clip switches don't stall when chat event buffers grow).
- On this board, free PSRAM before pack load is ~`2450–2525 KB`. Target
  **`<= 550 KB`** total across all 6 clips (e.g., `192×192`, `16 fps`,
  `crf=24` → `~500 KB`), leaving `~1.7 MB` free PSRAM during active H.264
  decoding.

## Custom per-state avatar animations

This board enables `CONFIG_MUSE_AVATAR_SYNC=y`, `CONFIG_MUSE_AVATAR_WHITE_MATTE=y`,
`CONFIG_MUSE_AVATAR_PREFER_DARK=y`, and `CONFIG_MUSE_AVATAR_ANIMATIONS=y`.

### State routing & token-rotation persistence

- [`muse_ui.c`](../components/muse/muse_ui.c) drives `pose.working` for
  `MUSE_PRESENCE_BUSY` and `MUSE_MODE_THINKING` (not only live voice calls),
  and [`muse_chat_session.cpp`](../components/muse/muse_chat_session.cpp)
  forwards `agent.status` `activity_code` values to
  `muse_avatar_motion_set_activity()`, enabling all 6 clips (`coverage: 63`):
  `idle`, `waking`, `working`, `making_something`, `waiting_for_subagents`, and
  `milestone_level_up`.
- [`avatar_sync.c`](../main/avatar_sync.c) binds `motion.dat` to the stable
  paired VM/device identity (`vm_url`, `noise_host`, `node_id`, `avatar_vm`,
  `hatch_host`, `hatch_vm`) instead of the rotating `refresh_token`, so routine
  overnight token maintenance does not invalidate USB-installed animation packs
  (re-pairing/unpairing still wipes `motion.dat`).
- Transient PSRAM shortfalls during `load_pack()` back off and retry instead of
  permanently latching `s_failed = true`.
- [`muse_chat_session.cpp`](../components/muse/muse_chat_session.cpp) keeps
  `/chat/subscribe` open while the screen is awake (`!s_resting`) instead of
  closing it permanently after `IDLE_CLOSE_US` (10 min), and reconnects on
  `CMD_WAKE` after sleep so status updates, animations, and option pickers
  never go silent on display-only boards.

### Exporting and installing native `"dark"` packs

- With `CONFIG_MUSE_AVATAR_PREFER_DARK=y`, `avatar_identity_pick_url()` selects
  Muse's native `"dark"` stills and `video_variants` first (pure `#000000`
  background with soft rim lighting, requiring no offline matting).
- Packs convert with standard `avatar_clips.py convert` and upload directly over
  USB to LittleFS (`/files/.muse-avatar-v1/motion.dat`) with **no firmware
  rebuild**, bound to the avatar's `source` hash:

  ```sh
  python tools/muse/avatar_clips.py export  --port /dev/cu.usbmodem1101 --directory /tmp/avatar_clips_dark --clips idle waking working making_something waiting_for_subagents milestone_level_up
  python tools/muse/avatar_clips.py convert --directory /tmp/avatar_clips_dark --output /tmp/avatar_clips_dark/avatar_motion_dark.mav --edge 192 --fps 16 --crf 24 --clips idle waking working making_something waiting_for_subagents milestone_level_up
  python tools/muse/avatar_clips.py install --port /dev/cu.usbmodem1101 /tmp/avatar_clips_dark/avatar_motion_dark.mav
  ```

- Keep exported MP4s, `.mav` packs, and Muse SDK tokens (`mgst_...`) outside
  the git repository.

## Serial debugging notes (macOS)

- Opening native USB-Serial/JTAG (`/dev/cu.usbmodem1101`) with `pyserial` on
  macOS can toggle DTR/RTS and reset the chip (`rst:0x15`). Wait for `Online`
  (or send `w` to wake the display and wait ~2 s) before querying
  `>avatar.motion` or `>status`.

## Validation

Verified on a Waveshare ESP32-S3-Touch-LCD-2-C (`ESP32-S3R8` rev v0.2, 16 MB
flash, 8 MB octal PSRAM):

- Boots, pairs over BLE (`MuseGadget-XXXXXX`), connects over Wi-Fi + Noise +
  Hatch, and stays online with `dma=64K/56K`, `int=71K/56K`, `psram=2354K`
  during active H.264 avatar playback.
- Live 6-clip native `"dark"` `.mav` pack (`501,631 bytes`, `192×192`, `16 fps`,
  `crf=24`, `coverage: 63`): survives cold boot (`running: true`, `failed: false`,
  `errors: 0`, `skipped_frames: 0`, `decode_us: ~22 ms`) and switches cleanly
  between `idle` (`clip: 0`) and `working` (`clip: 2`).
- Host unit tests in [`../tests/test_waveshare_s3_lcd2.py`](../tests/test_waveshare_s3_lcd2.py).
