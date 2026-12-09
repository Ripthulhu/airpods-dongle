# AirPods Dongle

Turn a **Raspberry Pi Pico 2 W** into a USB audio adapter for AirPods.
Use it for driverless stereo playback, Windows head-tracked surround with
AirPods Pro 3, or as a Bluetooth music relay from a phone.

**[Download firmware (UF2)](https://github.com/Ripthulhu/airpods-dongle/releases/latest/download/airpods_dongle.uf2)** ·
[Release notes and checksums](https://github.com/Ripthulhu/airpods-dongle/releases/latest) ·
[NTPods for Windows](https://github.com/Ripthulhu/ntpods/releases/tag/dongle-nightly) ·
[LibrePods for Android](https://github.com/Ripthulhu/librepods/releases/latest)

## Set up USB audio

1. Hold **BOOTSEL** while plugging the Pico 2 W into a computer with a USB data
   cable. Release it when the boot drive appears. Copy `airpods_dongle.uf2` to
   the drive. The Pico restarts automatically. Use the same UF2 for PC and
   phone dongles. Each board keeps its own pairing and settings when updated.
2. For a new pair, put the AirPods case in pairing mode with its light flashing
   white. On the powered Pico, hold **BOOTSEL** for at least one second and
   release before three seconds. For AirPods already saved on the dongle, press
   **BOOTSEL** once.
3. When the AirPods connect, select **AirPods Dongle** as the audio output.
   Windows lists it as **Headphones (AirPods Dongle)**. The headphones and
   microphone appear once the Bluetooth audio connection to the AirPods is up.

USB audio uses the host’s USB Audio Class 2 driver. Stereo playback and stem
controls work without a companion app or a custom Windows driver. The original
Pico W has insufficient RAM for this build. A phone used over USB needs host
(OTG) support and enough power for the Pico.

## Buttons and automatic switching

| BOOTSEL on a powered dongle | Result |
| --- | --- |
| One short press | Connect to the saved AirPods and request audio. With no saved pair, start searching for AirPods in pairing mode. |
| Two short presses | Toggle Game Mode on a supported AirPods connection. Game Mode starts off at power-up. |
| Hold for at least 1 second, release before 3 seconds | Start AirPods pairing. |
| Hold for at least 3 seconds, then release | Open phone Bluetooth pairing for 2 minutes. Pause playback and microphone use first. |

The LED is off while disconnected, solid while connected, and blinks while
searching for AirPods to pair. Game Mode On gives two brief pulses. Off gives
three seconds of darkness before the LED returns to its connection indication.

During USB AAC-ELD playback, Game Mode requests a 15 ms receiver target by
default. The Pico sends audio at its original pitch and uses USB Audio Class 2
feedback to maintain a separate 20 ms playback reserve.
[Game Mode and USB feedback](docs/GAME-TRANSITION.md#fixed-pcm-packet-pacing)

**Manual** is the default. Press once or choose **Connect** to request audio.
The AirPods can also initiate a connection themselves.

**Automatic** reconnects the saved pair in standby. Enable **Connect
automatically** in NTPods or run `python tools/airpods.py reconnect-policy auto`
with the players paused. The PC can see the dongle while a directly connected
phone still owns the AirPods. PC playback can return when the phone releases
audio. On AirPods Pro 3, starting PC playback can also acquire audio after
fresh idle reports from the buds. Phone music, ringing or call reports block
that automatic request. Two-host call handoff still needs a live call test.
[Routing details](docs/PHONE-TRANSPORT.md#audio-ownership-and-takeover)

## Windows spatial audio

For stereo, select the dongle directly. For 5.1 or 7.1, NTPods takes the
Windows mix from **Steam Streaming Speakers**, renders it with Steam Audio
and sends stereo to the dongle. Set Steam Streaming Speakers to 5.1 or 7.1,
then route your game or player to it. For games that follow the system default,
select Steam Streaming Speakers as the default before launching the game.

Wear your AirPods Pro 3, open **Spatial audio** in NTPods, calibrate each bud,
then select **Start head tracking**. In the listening room you can reposition
speakers, adjust soundstage width and compare ear profiles.
The firmware accepts requests up to 100 Hz with a 50 Hz cap in Game Mode.
Keep the dongle microphone idle while using head tracking.
[Windows setup and calibration](https://github.com/Ripthulhu/ntpods/blob/dongle-only/docs/PICO-DONGLE.md#spatial-audio)

## Bluetooth music relay

Keep the Pico powered. Hold **BOOTSEL** for at least three seconds and release.
In the phone’s Bluetooth settings, pair **AirPods Dongle** within two minutes.
This sends phone music to the AirPods already paired to the Pico. The relay
accepts LHDC v5 on compatible setups, with classic aptX or SBC available as
fallbacks.

The phone’s Bluetooth music connection selects the relay input and normally
hides the dongle’s USB audio endpoints. Disconnect **AirPods Dongle** in the
phone’s Bluetooth settings to return to USB, even if the phone player is
already paused. Bluetooth call audio through the relay is experimental and
disabled in releases. A phone connected by USB can still route calls over USB,
subject to its own audio routing.
[Phone bridge and call support](docs/PHONE-TRANSPORT.md)

## Controls and audio formats

[NTPods](https://github.com/Ripthulhu/ntpods/tree/dongle-only) provides Windows
11 x64 controls. [LibrePods](https://github.com/Ripthulhu/librepods/blob/main/android/DONGLE.md)
provides Android controls. Both use the dongle’s existing control interfaces.
The [AirPods CLI](docs/CLI.md) uses USB HID on Windows and `hidraw` on Linux or
Android. Close competing control apps before using the CLI.

```sh
python tools/airpods.py help
python tools/airpods.py status
python tools/airpods.py get mode
python tools/airpods.py set mode transparency
```

[Download the CLI ZIP](https://github.com/Ripthulhu/airpods-dongle/releases/latest/download/airpods-cli.zip).
USB playback accepts 48 kHz stereo float32, signed 32-bit PCM and signed 16-bit
PCM. The Bluetooth link to the AirPods prefers AAC-ELD and can fall back to AAC
or SBC. [Settings by model](docs/SETTINGS-PARITY.md) ·
[Hardware volume](docs/HOST-VOLUME.md) ·
[USB and motion protocol](docs/USB-CONTROL.md) ·
[Serial console and USB bootloader entry](docs/USB-CONTROL.md#usb-bootloader-entry)

## Build from source

GitHub Actions tests and publishes unified firmware from `main`.
`BUILD.json`, `COMMIT.txt` and `SHA256SUMS` in each release identify the build
and bind it to the source. For a local release-equivalent build, install Python
3, Git, CMake 3.17+, Ninja, Arm GNU Embedded C/C++ with newlib, and
`qemu-system-arm`. Run from the repo root in a POSIX shell.

```sh
python3 tools/prepare_sdk.py --sdk .sdk/pico-sdk
cmake -S . -B build -G Ninja \
  -DPICO_SDK_PATH="$PWD/.sdk/pico-sdk" \
  -DCMAKE_BUILD_TYPE=Release \
  -DAIRPODS_USB_FLOAT=ON \
  -DAIRPODS_HEAD_TRACKING=ON \
  -DAIRPODS_PIXEL_PACKET_PACING=ON \
  -DAIRPODS_USB_EXPLICIT_FEEDBACK=ON \
  -DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=ON \
  -DAIRPODS_EXPERIMENTAL_RADIO0076=ON
cmake --build build --parallel 2
```

The output is `build/airpods_dongle.uf2`. The SDK helper pins Pico SDK 2.3.1
and verifies the radio transport patches. Run `python3 tools/test.py --sanitize`
for native regression checks. [Firmware CI](https://github.com/Ripthulhu/airpods-dongle/actions/workflows/firmware.yml) ·
[Developer documentation](docs/README.md)

When bumping the firmware version, add `docs/releases/<version>.md` with a
short account of what changed since the previous release and why it matters
in use. Link directly to technical details when helpful. The publisher adds
the build configuration, validation summary, attached files and source commit.
[0.1.72 release notes](https://github.com/Ripthulhu/airpods-dongle/releases/tag/v0.1.72-6bfc536268f6)

## Attribution

Based on [USBPods](https://github.com/wasdwasd0105/USBPods-Pico2W) and
[han-um’s two-way audio fork](https://github.com/han-um/USBPods-Pico2W-2-way-audio-implement).
The AACP microphone path derives from
[LibrePods PR 655](https://github.com/librepods-org/librepods/pull/655).
NTPods supplies reference behavior for startup, ownership and recovery.

Source revisions are pinned in [SOURCES.json](SOURCES.json).
See [LICENSE](LICENSE), [LICENSE.Apache-2.0](LICENSE.Apache-2.0) and the
third-party notices included in each release.
