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

An ESP32-S3 board with a 2-inch 240×320 capacitive touch display, an OV5640
5 MP camera, and a QMI8658 6-axis IMU. It has no built-in microphone or
speaker, and runs without the home-network LAN tunnel.

## What it can do

- Shows Muse's avatar and live status on the 240×320 screen.
- When Muse asks a multiple-choice question (text options widget), opens a
  scrollable touch picker on screen so the user can tap an answer directly.
- Swipe right from the main screen to reread Muse's latest written reply;
  swipe left for Settings.
- If it lists `camera.capture`, Muse can capture a still JPEG frame from the
  onboard OV5640 camera when asked. The camera stays powered down when idle.
- Supports lift-to-wake via the onboard QMI8658 accelerometer (enable under
  **Settings > Auto-sleep**).
- If it lists `display.*` commands, Muse can show images on its screen until
  dismissed by touch or `display.show_animation`.
- `device.health` reports battery voltage when powered from a LiPo cell.

## Controls

- **Touch screen:** tap to answer Muse's option questions, swipe right for the
  latest reply, swipe left for Settings, or tap to confirm pairing.
- **BOOT button (GPIO 0):** press to confirm pairing or wake the screen; hold
  5 seconds from SAFE mode to restart normally.

## Recovery

- **Settings > Reset pairing** forgets Wi-Fi and the pairing; set it up again
  in the Muse app.
- If it is frozen, press the **RESET** button or reconnect USB power.

## Limits

- No microphone or speaker: voice notes, live voice calls, wake word, and
  spoken replies are not available.
- No home-network tunnel or `device.discover` LAN bridge.
- Commands work only while connected to Wi-Fi.
