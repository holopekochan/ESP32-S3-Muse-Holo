# ESP32-S3-Muse (GOOUUU ESP32-S3-CAM V1.5)

Muse voice gadget firmware port for the **GOOUUU ESP32-S3-CAM V1.5** (N16R8) on the V2 carrier board, built as a source patch and config overlay on top of Meta's open-source [Muse Gadget SDK](https://github.com/facebookincubator/muse-gadget-sdk).

> **Note:** The on-screen avatar and local wake word in this build have been customized to **Holo** (*"Hey Holo"*), while the underlying firmware, pairing, voice call, and AI assistant layer remain **Muse**.

<p align="center">
  <img src="docs/demo.jpg" alt="GOOUUU ESP32-S3-CAM V1.5 running Muse firmware with Holo avatar" width="320" />
</p>

## Hardware

- **Module:** GOOUUU ESP32-S3-CAM V1.5 (ESP32-S3 N16R8 — 16 MiB quad flash, 8 MiB octal PSRAM) on the V2 carrier
- **Display:** 240 × 320 ST7789 portrait LCD (USB-C connector at the bottom; GPIO19/20 used by the display)
- **Audio:** I2S MEMS microphone + MAX98357A speaker amplifier
- **Camera:** OV3660 parallel DVP sensor (on-demand VGA/QVGA JPEG capture)
- **USB / Console:** CH340 UART0 bridge at 115200 baud (opening the serial port resets the board)
- **Power:** Use a **5 V / 2 A wall adapter** for full 240 MHz CPU + full speaker volume operation (PC USB ports can brown out under simultaneous Wi-Fi TX + speaker load).

## Features Included

- **Board & UI support (`goouuu-s3-cam-v15`):** Portrait 240 × 320 LVGL UI with custom animated Holo avatar, direct LEDC backlight control, and automatic background Wi-Fi startup with retry backoff.
- **Live Voice Calls & Greeting:** Tap **SW3 (BUTTON2, GPIO46)** to start/end a live Wi-Fi voice call with Muse (with greeting enabled), or hold SW3 to send a voice note.
- **Local "Hey Holo" Wake Word:** On-device ESP-SR MultiNet5 (`mn5q8_en`) wake-word detection loaded from LittleFS (`/files/models/hey_holo_mn5.bin`), with DC-blocked + 120 Hz high-pass mic preprocessing, WebRTC noise suppression, 14 pronunciation variants, and an on-device **Train wake** menu flow (saves personalized variants to NVS).
- **On-Demand Camera (`camera.capture`):** Captures an upright OV3660 JPEG (VGA with automatic QVGA fallback) during calls while briefly quieting speaker DMA and powering down the sensor between shots.
- **Persistent Crash & Stage Diagnostics:** Records boot/call checkpoints and watchdog/brownout crash details across reboots in NVS (`goouuu_diag`).

## Controls

- **SW3 / BUTTON2 (GPIO46):** Tap to start or hang up a live call; hold to record a voice note and release to send.
- **SW2 / BUTTON1 / BOOT (GPIO0):** Navigate and confirm in the on-device physical menu (Wi-Fi, Wake word, Train wake, Volume, Brightness, Reset pairing).
  - Enable **Wake word**, wait for **Listening**, and say **"Hey Holo"** to start a hands-free call.
  - Use **Train wake** in the menu to record 12 s (say "Hey Holo" ~5 times) and save the best-matching variants to NVS.

## Repository Contents

- [`goouuu-muse.patch`](goouuu-muse.patch) — Complete binary-safe Git patch against [Muse Gadget SDK commit `7e79a38`](https://github.com/facebookincubator/muse-gadget-sdk/tree/7e79a38c6d8a0444b112fddb7847396bccc06e96).
- [`sdkconfig.holo`](sdkconfig.holo) — Non-secret ESP-IDF configuration overlay (240 MHz CPU, full speaker range, MultiNet5 wake word, call greeting, diagnostics).
- [`LICENSE`](LICENSE) — Apache-2.0 license (matching the upstream Muse Gadget SDK).

## Build From Source

Requires **ESP-IDF v6.0.3** with the `esp32s3` toolchain installed (`./install.sh esp32s3`).

```bash
MUSE_REPO=/absolute/path/to/ESP32-S3-Muse
SDK=/absolute/path/to/muse-gadget-sdk
BUILD=/absolute/path/to/goouuu-build
IDF=/absolute/path/to/esp-idf-v6.0.3

git clone https://github.com/facebookincubator/muse-gadget-sdk.git "$SDK"
git -C "$SDK" checkout --detach 7e79a38c6d8a0444b112fddb7847396bccc06e96
git -C "$SDK" apply --check "$MUSE_REPO/goouuu-muse.patch"
git -C "$SDK" apply --binary "$MUSE_REPO/goouuu-muse.patch"

. "$IDF/export.sh"
cd "$SDK/esp32"
idf.py -B "$BUILD" -DIDF_TARGET=esp32s3 -DSDKCONFIG="$BUILD/sdkconfig" \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-goouuu-s3-cam-v15;$MUSE_REPO/sdkconfig.holo" \
  build

APP="$BUILD/muse-gadget.bin"
test -s "$APP" && test "$(wc -c < "$APP")" -le 4194304
sha256sum "$APP"
```

> **Note:** Never commit built binaries containing private SDK tokens or device backups to Git. Keep them outside the repository.

## Adding Your Muse SDK Token

Every gadget needs a personal SDK token from [gadgets.muse.ai/settings/sdk-tokens](https://gadgets.muse.ai/settings/sdk-tokens) (Account → SDK tokens) before it can pair. You can supply it in either of two ways:

1. **Over serial after flashing (recommended — keeps the built `.bin` token-free):**  
   Connect to the CH340 UART console at `115200` baud and send:
   ```text
   >sdk_token=mgst_YOUR_TOKEN_HERE
   ```
   The board saves the token to NVS, replies `@sdk_token ok`, and restarts with it. A token stored in NVS takes precedence over any build-time token.
2. **Embedded at build time:**  
   Before building, run `idf.py -B "$BUILD" -DSDKCONFIG="$BUILD/sdkconfig" menuconfig` and set **ESP32 Device SDK → Muse Gadgets SDK token**, then run `idf.py build`. Keep the resulting binary private.

## Flashing

### 1. First-time installation (blank N16R8 board)

Flash the bootloader, partition table, OTA metadata, and app image together:

```bash
PORT=/dev/ttyUSB0
idf.py -B "$BUILD" -p "$PORT" flash
```

Boot once, confirm the partition layout (`esp32/partitions_muse.csv`), and pair the device:
- Enter your SDK token privately via the device console (see upstream `esp32/README.md`).
- In the Muse app, open **Settings → Devices → Developer mode → Add Device** and confirm on the board with SW2.
- Complete any initial owner reset **before** installing the wake-word model (resetting pairing erases the `files` partition).

### 2. App-only update (preserves Wi-Fi, pairing, and wake-word files)

Check the boot log to confirm the active OTA slot (`ota_0` is `0x20000`, `ota_1` is `0x420000`). If needed, enter download mode by holding **BOOT (SW2)**, tapping **RESET**, and releasing **BOOT**.

```bash
PORT=/dev/ttyUSB0
APP_OFFSET=0x20000
esptool --chip esp32s3 --port "$PORT" --after no-reset write-flash "$APP_OFFSET" "$APP"
esptool --chip esp32s3 --port "$PORT" verify-flash "$APP_OFFSET" "$APP"
```

### 3. Installing the "Hey Holo" Wake-Word Model

Package the three verified `mn5q8_en` files from the pinned ESP-SR managed component (Python 3.11+):

```bash
PRIVATE=$(mktemp -d)
chmod 700 "$PRIVATE"
cd "$SDK/esp32"

python3 components/muse_wakeword/models/pack_hey_holo.py \
  managed_components/espressif__esp-sr/model/multinet_model/mn5q8_en \
  "$PRIVATE/hey_holo_mn5.bin"

python3 -m venv "$PRIVATE/venv"
"$PRIVATE/venv/bin/python" -m pip install littlefs-python==0.19.1
```

Put the board in download mode, read its `files` partition (`0xA30000`, size `0x400000`), inject `/files/models/hey_holo_mn5.bin`, and write it back:

```bash
esptool --chip esp32s3 --port "$PORT" --after no-reset \
  read-flash 0xA30000 0x400000 "$PRIVATE/files-before.lfs"

"$PRIVATE/venv/bin/python" tools/muse/goouuu_holo_files.py \
  "$PRIVATE/files-before.lfs" "$PRIVATE/hey_holo_mn5.bin" "$PRIVATE/files-with-holo.lfs"

esptool --chip esp32s3 --port "$PORT" --after no-reset \
  write-flash 0xA30000 "$PRIVATE/files-with-holo.lfs"
esptool --chip esp32s3 --port "$PORT" \
  verify-flash 0xA30000 "$PRIVATE/files-with-holo.lfs"
```

Restart the board and enable **Wake word** in the physical menu.

## Running Host Unit Tests

After applying the patch to `$SDK`:

```bash
cd "$SDK/esp32"
python3 -m unittest discover -s tests -p 'test_goouuu_*.py'
```

## License

Apache-2.0. See [`LICENSE`](LICENSE). Based on [facebookincubator/muse-gadget-sdk](https://github.com/facebookincubator/muse-gadget-sdk).
