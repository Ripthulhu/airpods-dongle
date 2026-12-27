# Build and test the Pico 2 W firmware

A push to `main` on Ripthulhu/airpods-dongle runs the firmware tests and
release workflow. Pull requests run checks without publishing.
`BUILD.json`, `COMMIT.txt` and `SHA256SUMS` in each release identify the build
and bind it to the source.

## Build the release configuration

Run these commands from the repository root in a POSIX shell. On Ubuntu
24.04, install the same toolchain as [firmware CI](../.github/workflows/firmware.yml).

```sh
sudo apt-get update
sudo apt-get install build-essential cmake ninja-build python3 git pkg-config \
  libusb-1.0-0-dev gcc-arm-none-eabi libnewlib-arm-none-eabi \
  libstdc++-arm-none-eabi-newlib qemu-system-arm
```

The release includes head tracking, USB feedback and packet pacing. CI also
builds with head tracking disabled to catch compilation regressions. Use the
release configuration for a board you plan to use with NTPods.

```sh
python3 tools/prepare_sdk.py --sdk .sdk/pico-sdk
cmake -S . -B build -G Ninja \
  -DPICO_SDK_PATH="$PWD/.sdk/pico-sdk" \
  -DCMAKE_BUILD_TYPE=Release \
  -DAIRPODS_USB_FLOAT=ON \
  -DAIRPODS_HEAD_TRACKING=ON \
  -DAIRPODS_PIXEL_PACKET_PACING=ON \
  -DAIRPODS_USB_EXPLICIT_FEEDBACK=ON \
  -DAIRPODS_USB_ELD_RTP_RESTART=ON \
  -DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=ON \
  -DAIRPODS_MIC_QUEUE_TIMING=OFF \
  -DAIRPODS_EXPERIMENTAL_RADIO0076=ON
cmake --build build --parallel 2
```

The output is `build/airpods_dongle.uf2`. The SDK helper pins Pico SDK 2.3.1
and verifies the radio transport patches. Rerun the helper for an existing SDK
checkout before rebuilding. The case finder needs the BTstack patch that frees a
failed LE connection slot and keeps LE cancellation available if a classic
connection command fails. Follow the [USB setup](../README.md#set-up-usb-audio) to install it.

## Test a change

```sh
python3 tools/gen_protocol.py --check
python3 tools/test.py --sanitize
python3 tools/test_case_sdk.py --sdk .sdk/pico-sdk --sanitize
python3 tools/test_rtp_sdk.py --sdk .sdk/pico-sdk --sanitize
python3 tools/test_volume_sdk.py --sdk .sdk/pico-sdk --sanitize
python3 tools/test_cyw43_transport.py --sdk .sdk/pico-sdk --sanitize
python3 tools/test_phone_codecs.py --sdk .sdk/pico-sdk --sanitize
python3 tools/lhdc_probe/run.py --sanitize
```

The SDK tests use the patched checkout prepared above. The case test simulates
controller events with two classic links open. Check simultaneous scanning and
initiation, continued case advertisements and audio quality on real hardware.
See the workflow for the additional radio checks and packaging gates.
Software checks can verify
packet ordering and decoded levels. For changes to playback, check the
physical board too. Compare first start, a pause long enough to suspend
Bluetooth, phone takeover and return, and microphone open and close.
Record the codec, Game Mode target and which transitions were audible.

## Publish from main

[Firmware CI](https://github.com/Ripthulhu/airpods-dongle/actions/workflows/firmware.yml) ·
[Developer documentation](README.md)

When bumping the firmware version, add `docs/releases/<version>.md` with a
short account of what changed since the previous release and why it matters
in use. Link directly to technical details when helpful. The publisher adds
the build configuration, validation summary, attached files and source commit.
[0.1.72 release notes](https://github.com/Ripthulhu/airpods-dongle/releases/tag/v0.1.72-6bfc536268f6)
