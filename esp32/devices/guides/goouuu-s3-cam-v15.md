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
# GOOUUU ESP32-S3-CAM V1.5

This linked gadget is a GOOUUU ESP32-S3-CAM V1.5 on the V2 carrier. Its Espressif ESP32-S3 microcontroller runs firmware built with the Muse Gadget SDK and ESP-IDF. The board handles the microphone, speaker, screen, buttons and OV3660 camera. The Muse AI runs in the cloud. The animated face on the screen is the gadget's local avatar.

## Voice and controls

- Tap SW3 (BUTTON2) to start a live Wi-Fi call with Muse. Tap again to hang up. Wait for Muse to finish speaking before replying.
- On the hands-free live-call build, enable Wake word on the gadget. Say the configured phrase to start a live call. The ESP32-S3 detects the wake phrase locally. Tap SW3 to hang up.
- Hold SW3 to record a voice note and release it to send. The reply appears on the screen.
- SW2 (BUTTON1, BOOT) operates the on-device menu. The 240×320 portrait screen shows the avatar and connection status, with USB at the bottom.

## Camera

For a request such as “What do you see in front of you?”, use this linked gadget's `camera.capture` command with no arguments. The ESP32-S3 sends one JPEG from its OV3660 to Muse, which interprets the returned image. A call carries audio by default. Each new view needs another capture. If capture fails, report the error and ask the user to try again.

## Recovery

Settings > Reset pairing forgets the saved pairing and Wi-Fi. Disconnect and reconnect the USB cable to restart a frozen board.
