# AirPods Dongle

Use your AirPods as **USB headphones and a microphone** on Windows or Linux
with a **Raspberry Pi Pico 2 W**. The Pico handles Bluetooth and encodes the
audio. Stereo playback, stem controls and Game Mode work without a companion
app on supported AirPods.

**[Download the UF2](https://github.com/Ripthulhu/airpods-dongle/releases/latest/download/airpods_dongle.uf2)**
· [Python CLI](https://github.com/Ripthulhu/airpods-dongle/releases/latest/download/airpods-cli.zip)
· [NTPods for Windows](https://github.com/Ripthulhu/ntpods/releases/tag/dongle-nightly)
· [Release notes and checksums](https://github.com/Ripthulhu/airpods-dongle/releases/latest)

[What's in 0.2.2](docs/releases/0.2.2.md) covers recovery after Bluetooth
stalls, volume after USB wake and switching the microphone on and off.

## What do I need?

| What you want to do | What you need |
| --- | --- |
| [Listen, make USB calls and use the stems](#set-up-usb-audio) | Pico 2 W, USB data cable and the built-in USB Audio Class 2 driver. The original Pico W has too little RAM. |
| [Switch between PC and phone](#switch-between-pc-and-phone) | A phone paired directly to the AirPods for two-host switching, or paired to the Pico for Bluetooth music relay. |
| [Use Game Mode](#game-mode) | AirPods Pro 3 with firmware version 8 or later, AAC-ELD and Bluetooth delay reporting. |
| [Hear head-tracked surround](#windows-spatial-audio) | AirPods Pro 3, Windows 11 x64, NTPods and Steam Streaming Speakers. |
| [Adjust AirPods settings](#controls-and-diagnostics) | NTPods on Windows or Python 3.10+ on Windows or Linux. |
| [Check and install AirPods firmware](#update-the-airpods-from-windows) | A compatible earbud and case combination, a Windows PC and the matching updater. |

## Set up USB audio

1. Hold **BOOTSEL** while plugging the Pico 2 W into a computer with a USB data
   cable. Release it when the boot drive appears. Copy `airpods_dongle.uf2` to
   the drive. The Pico restarts automatically. Each board keeps its own
   pairing and settings when updated.
2. For a new pair, put the AirPods case in pairing mode with its light flashing
   white. On the powered Pico, hold **BOOTSEL** for at least one second and
   release before three seconds. For AirPods already saved on the dongle, press
   **BOOTSEL** once.
3. When the AirPods connect, select **AirPods Dongle** as the audio output.
   Windows lists it as **Headphones (AirPods Dongle)**. The headphones and
   microphone appear once the Bluetooth audio connection to the AirPods is up.

USB playback accepts 48 kHz stereo float32, signed 32-bit PCM and signed
16-bit PCM. The Bluetooth link prefers AAC-ELD and can fall back to AAC or SBC.
[Quiet stereo handling](docs/ANDROID-PROTOCOL-PARITY.md#playback-and-recovery)
preserves low-level detail in sparse AAC-ELD bands when one channel is much
louder.

To **update the Pico**, pause playback and close the microphone and head
tracking first. Repeat step 1 with the new UF2. For the earbuds or case,
use the [AirPods updater](#update-the-airpods-from-windows).

### Button and LED

| BOOTSEL on a powered dongle | Result |
| --- | --- |
| One short press | Connect to the saved AirPods and request audio. With no saved pair, start searching for AirPods in pairing mode. |
| Two short presses | Toggle Game Mode on a supported AirPods connection. Game Mode starts off at power-up. |
| Hold for at least 1 second, release before 3 seconds | Start AirPods pairing. |
| Hold for at least 3 seconds, then release | Open phone Bluetooth pairing for 2 minutes. Pause playback and microphone use first. |

The LED is off while disconnected, solid while connected, and blinks while
searching for AirPods to pair. Game Mode On gives two brief pulses. Off gives
three seconds of darkness before the LED returns to its connection indication.

## Feature availability

The following covers the **0.2.2 source tree**. Check the version on the
[release page](https://github.com/Ripthulhu/airpods-dongle/releases/latest)
and use the CLI from the same release as the UF2. A model can support settings
without supporting head tracking or updates.

| Feature | Status | Scope |
| --- | --- | --- |
| Stereo, microphone and [hardware volume](docs/HOST-VOLUME.md) | Available | The USB endpoint appears once Bluetooth audio connects. Stem swipes and USB master volume share AirPods gain on supported hosts. |
| [Battery, wear state and listening controls](docs/SETTINGS-PARITY.md) | Model dependent | Settings profiles cover AirPods 1–5, Pro 1–3 and Max models. The CLI shows what the connected device reports. |
| Automatic Ear Detection and Conversation Awareness | Available | Pause and resume compatible USB players. Speech lowers USB or relay music without changing the volume slider. The new speech stages still need listening checks. |
| [Low-latency playback and recovery](docs/GAME-TRANSITION.md) | Available | 60 ms receiver target by default. Change it with the CLI. A brief glitch can still occur at the start of a phone handoff. |
| [Recovery without restarting music](docs/AUDIO-CONTINUITY.md#recovering-on-the-same-usb-stream) | Preview | During USB AAC-ELD playback with Game Mode and the mic off, the Pico can keep the stream open after a Bluetooth stall. A short skip is still possible. |
| [Head tracking](docs/USB-CONTROL.md#head-tracking-preview) | Pro 3 | Up to 100 Hz requested, capped at 50 Hz in Game Mode. NTPods renders the surround mix on the PC. |
| [Hearing profile backup](docs/CLI.md#hearing-profile-backup) | Read-only | Pro 3 on 9B47. Save a plain file and compare it after reconnecting. Keep the file private. |
| [AirPods firmware updates](docs/CLI.md#update-support) | Preview | Seven model and case combinations. Case installs and support beyond Pro 3 are experimental. |
| [Charge to Full Now](docs/ANDROID-PROTOCOL-PARITY.md#temporary-full-charge) | Experimental | Request a four-hour exception on Pro 3 with 9B47 and optimized charging enabled. Only submission can be confirmed. |
| [Bluetooth phone calls through the relay](docs/PHONE-TRANSPORT.md#phone-calls-over-bluetooth-disabled-by-default) | Disabled in releases | The relay carries music. Use the USB microphone for PC calls. |

## Game Mode

Double-press **BOOTSEL** during playback to switch modes. The switch starts
off after power-up. The Pico remembers your [receiver target](docs/CLI.md#game-mode-receiver-buffer)
across restarts. Choose **60 ms** for more tolerance of uneven packet
delivery, or try 30 or 15 ms while playback and the mic are idle.

```sh
python tools/airpods.py get game-buffer
python tools/airpods.py set game-buffer 60
```

The target describes buffering inside the AirPods. The Pico separately aims
to keep **20 ms** of USB audio in reserve. Neither value measures total
listening latency. After a phone handoff or a pause that suspends Bluetooth,
the Pico refills the normal 150 ms buffer before requesting Game Mode again.
The USB sender changes packet timing to maintain pitch.

## Switch between PC and phone

### Phone connected directly to the AirPods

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

If the phone cannot share the connection, [disconnect the dongle from the
AirPods](docs/CLI.md#pairing-and-connections) before using the phone.
Use `connect` to take them back without pairing again.

### Bluetooth music relay

Keep the Pico powered. Hold **BOOTSEL** for at least three seconds and release.
In the phone’s Bluetooth settings, pair **AirPods Dongle** within two minutes.
This sends phone music to the AirPods already paired to the Pico. The relay
accepts LHDC v5 on compatible setups, with classic aptX or SBC available as
fallbacks.

The phone’s Bluetooth music connection selects the relay input and normally
hides the dongle’s USB audio endpoints. Disconnect **AirPods Dongle** in the
phone’s Bluetooth settings to return to USB, even if the phone player is
already paused.
[Phone bridge and call support](docs/PHONE-TRANSPORT.md)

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

## Update the AirPods from Windows

Use the updater for the **AirPods themselves**. To update the Pico, use
the [UF2 instructions](#set-up-usb-audio). The Pico carries the update
messages over Bluetooth. The PC fetches and verifies the package from Apple
and requests case signing when required.

See [AirPods firmware in NTPods](https://github.com/Ripthulhu/ntpods/blob/dongle-only/docs/PICO-DONGLE.md#airpods-firmware).
For the CLI, check the [model and case list](docs/CLI.md#update-support).
It includes Pro 3, Pro 2 Lightning and USB-C, AirPods 4 with and without ANC,
and both AirPods 5 case variants. Start with a read-only check.

```powershell
python tools/airpods.py check-update
python tools/airpods.py check-update --verify-download
```

Neither command installs anything. Follow the [installation guide](docs/CLI.md#install-airpods-firmware-over-usb)
to update both earbuds or [only the case](docs/CLI.md#update-only-the-charging-case).
After reconnecting, verify the **active** build on each updated component.

## Controls and diagnostics

Use [NTPods](https://github.com/Ripthulhu/ntpods/tree/dongle-only) on Windows,
or extract the [CLI ZIP](https://github.com/Ripthulhu/airpods-dongle/releases/latest/download/airpods-cli.zip)
and run these commands from the `airpods-cli` folder. Close other control
apps before using the CLI. On Linux, allow access to the dongle's `hidraw` device.

```sh
python tools/airpods.py status
python tools/airpods.py settings
python tools/airpods.py get mode
python tools/airpods.py set mode transparency
```

| If you notice… | Try this |
| --- | --- |
| No USB headphones | Check `python tools/airpods.py status`. Connect the saved AirPods with one press. Disconnect a phone paired to the Pico's music relay. |
| Audio stays distorted | Keep AAC-ELD music playing, close microphone input and run `python tools/airpods.py restart-audio`. It briefly interrupts audio on the same connection and preserves the Game Mode choice. |
| The listening room stops following you | Run `python tools/airpods.py motion-status` to see which bud is primary and where reports stop. |
| Hitches while the mic is open | `python tools/airpods.py mic-timing` shows the current or last high-quality mic session without opening the microphone. |

See the [CLI command list](docs/CLI.md#commands), [saved diagnostics and receiver reports](docs/ANDROID-PROTOCOL-PARITY.md#diagnostics),
[USB protocol](protocol/README.md), [build instructions](docs/BUILD.md) and
[documentation index](docs/README.md).

## Attribution

Based on [USBPods](https://github.com/wasdwasd0105/USBPods-Pico2W) and
[han-um’s two-way audio fork](https://github.com/han-um/USBPods-Pico2W-2-way-audio-implement).
The AACP microphone path derives from
[LibrePods PR 655](https://github.com/librepods-org/librepods/pull/655).
NTPods supplies reference behavior for startup, ownership and recovery.

Source revisions are pinned in [SOURCES.json](SOURCES.json).
See [LICENSE](LICENSE), [LICENSE.Apache-2.0](LICENSE.Apache-2.0) and the
third-party notices included in each release.
