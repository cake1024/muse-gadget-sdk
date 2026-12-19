# Visual Toy Apps for Waveshare ESP32-S3-Touch-AMOLED-1.75C

Ten high-contrast WebAssembly (`MUSE_APPS=1`) apps designed for the
466×466 round CO5300 AMOLED display, CST9217 touch panel, side buttons, and
QMI8658 6-axis IMU.

| App | Folder | Controls |
|---|---|---|
| **Plasma Globe** | `plasma-globe/` | Touch & drag to pull crackling plasma bolts to your finger. Top/bottom button (or double-tap core) cycles 4 palettes. |
| **Kaleidoscope** | `neon-kaleidoscope/` | Drag to paint neon mandalas with 6×/8×/12×/16× dihedral symmetry. Top button cycles symmetry, bottom button cycles palettes, double-tap clears, long-press bottom blooms fresh seed. |
| **Holo 3D** | `holo-3d/` | Flick to spin 3D/4D holograms (Icosahedron, 4D Tesseract, Torus Knot, Merkaba) with inertia. Tap or top button switches shape; bottom button switches theme & wireframe/shaded mode. |
| **Orbit Arcade** | `orbit-arcade/` | Drag around the circle to steer the curved neon rim paddle and smash rotating brick rings. Tap to launch/restart; top or bottom button restarts. |
| **Labyrinth** | `neon-labyrinth/` | Tilt the device (QMI8658 `accel` capability, with touch-drag fallback) to roll the neon marble through rotating concentric gates to the center portal. Bottom button zeros tilt; top button resets/advances level. |
| **Neon Dice** | `neon-dice/` | Shake or tap to roll D6 (with glowing pips), D20 (with NAT 20/NAT 1 bursts & sound effects), D4, D8, D10, D12, or D100 in 1×–4× pools with live totals, history, and dice roll audio (`speaker` capability). Swipe left/right or top button cycles die type; swipe up/down or bottom button cycles dice count. |
| **Safe Cracker** | `safe-cracker/` | Tactile 0–39 rotary vault dial (`gyro` + `speaker` capabilities). Twist the puck flat in your hand or drag circularly around the bezel in alternating CW/CCW directions; listen for resonant proximity ticks and the metallic tumbler-drop double-click on the secret notch, then hold steady (0.55 s) or tap the center hub to lock each tumbler. Top button starts a fresh vault; bottom button short press cycles difficulty (3-Dial / 4-Dial / 5-Dial); bottom button long press cycles visual theme (Vault Brass / Cyber Cyan / Stealth Crimson). |
| **Bomb Defusal** | `bomb-defusal/` | Steady-hand core containment & party Hot Potato game (`accel` + `gyro` + `speaker` capabilities). Tap or press top button to calibrate your hand angle and arm the core. In **Defuse** mode, keep the unstable glowing core inside the shrinking containment ring while holding each pulsing rim node steady to cut its wire before the fuse or tremor instability blows. In **Hot Potato** mode, pass the puck smoothly on a hidden fuse (jolts burn extra fuse time; tap on catch to log a pass). Bottom button short press switches mode (Defuse / Hot Potato); bottom button long press cycles difficulty (Rookie / Agent / EOD Pro). |
| **Vinyl Jukebox** | `vinyl-jukebox/` | Spinning turntable chiptune music box (`speaker` capability) with rotating grooves, specular sheen arcs, articulated tonearm, outer progress ring, 8 pitch-reactive EQ bars, and 6 looping melodies (Korobeiniki, Ode to Joy, Fur Elise, Starlight, Greensleeves, Neon Run). Tap record to play/pause; drag circularly to scrub with scratch ticks; swipe left/right or press top button for next/previous track; bottom button short press cycles tempo (`0.8X`/`1.0X`/`1.25X`), long press cycles volume (`40%`/`70%`/`95%`). |
| **Melody Simon** | `melody-simon/` | Four-pad luminous curved bezel musical memory & ear-trainer game (`speaker` capability). Tap center hub to start or replay; tap the 4 glowing rim quadrants to repeat sequences (**SIMON** mode) or identify mystery intervals after a root cue (**EAR** mode). Top button replays motif (or restarts); bottom button short press switches mode (`SIMON` / `EAR`), long press cycles scale (`MAJOR` / `MINOR` / `PENTA`). |

Hold the **top button for 2 seconds** inside any app to exit back to the launcher/face.

## Build & Install

Compile all 10 apps (using a Python venv with `ziglang` or `WASI_SDK`):

```sh
for app in plasma-globe neon-kaleidoscope holo-3d orbit-arcade neon-labyrinth neon-dice safe-cracker bomb-defusal vinyl-jukebox melody-simon; do
  ~/gadget-venv/bin/python esp32/components/muse_apps/sdk/build.py "esp32/apps/$app"
done
```

Flash firmware with `MUSE_APPS=1` (includes QMI8658 `accel` + `gyro` capabilities), enable **Run apps** in Settings on the device, then install all 10 apps to the on-device launcher over USB:

```sh
cd esp32
MUSE_APPS=1 tools/muse/board.sh build s3
MUSE_APPS=1 tools/muse/board.sh flash s3 /dev/cu.usbmodem1101

for app in plasma-globe neon-kaleidoscope holo-3d orbit-arcade neon-labyrinth neon-dice safe-cracker bomb-defusal vinyl-jukebox melody-simon; do
  python3 tools/muse/app.py --port /dev/cu.usbmodem1101 --install-file "apps/$app/app.wasm"
done
```
