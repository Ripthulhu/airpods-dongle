# AirPods Dongle guides

Start with [USB setup](../README.md#set-up-usb-audio) and
[feature availability](../README.md#feature-availability). Use the CLI from
the same release as the Pico firmware.

## Using the dongle

| Task | Guide |
| --- | --- |
| Connect a pair or switch hosts | [Button and LED](../README.md#button-and-led), [manual and automatic reconnect](CLI.md#reconnect-policy), [switch between PC and phone](../README.md#switch-between-pc-and-phone) |
| Check a reading or change a setting | [CLI commands](CLI.md#commands), [values](CLI.md#setting-values) and [model checks](SETTINGS-PARITY.md) |
| Update the Pico | [Install the UF2](../README.md#set-up-usb-audio) or [enter the bootloader over USB](USB-CONTROL.md#usb-bootloader-entry) |
| Update the AirPods | [Models](CLI.md#update-support), [preparation](CLI.md#prepare-for-either-update), [earbuds](CLI.md#update-both-earbuds), [case](CLI.md#update-only-the-charging-case) and [NTPods updater](https://github.com/Ripthulhu/ntpods/blob/dongle-only/docs/PICO-DONGLE.md#airpods-firmware) |
| Tune playback | [Game Mode target](CLI.md#game-mode-receiver-buffer), [host volume](HOST-VOLUME.md) and [Windows spatial audio](../README.md#windows-spatial-audio) |
| Inspect a failure | [Motion, receiver and stored reports](CLI.md#motion-and-receiver-diagnostics), [microphone timing](CLI.md#high-quality-microphone-timing) and [late packets](AUDIO-CONTINUITY.md#single-late-usb-packet) |
| Work with an existing hearing profile | [Read-only backup and comparison](CLI.md#hearing-profile-backup), [supported adjustments](CLI.md#hearing-adjustments) and [limits](SETTINGS-PARITY.md#deliberately-unavailable) |
| Customize the stems or find the case | [Triple-press assignments](CLI.md#triple-press-shortcuts) and [Find nearby](USB-CONTROL.md#find-nearby) |

## Firmware and client development

- [Build and test](BUILD.md) the Pico firmware with the SDK and patches used by CI.
- [Control protocol](../protocol/README.md) maps tasks to reports and
  describes how to update the generated definitions, NTPods exports and
  shared test vectors.
- [USB reports](USB-CONTROL.md) cover discovery, sessions and paging.
  The [typed feature table](CONTROL-EXTENSIONS.md#settings-rpc-additions)
  lists IDs 1–37, including legacy and reserved entries.
- [Motion status](USB-CONTROL.md#motion-status) describes service changes
  and pose counters. [Primary earbud status](USB-CONTROL.md#primary-earbud-status)
  works even in builds without head tracking.
- [Phone connections and audio ownership](PHONE-TRANSPORT.md) explains how
  the PC shares the AirPods with a directly connected phone.
- [AAC-ELD](../aac-eld-apple.md), [USB continuity](AUDIO-CONTINUITY.md),
  [Game Mode and feedback](GAME-TRANSITION.md) and [CYW43 transport](CYW43-TRANSPORT.md)
  trace audio from the host to the radio.

## Evidence and limits

- [Source revisions](../SOURCES.json) and [implementation notes](IMPLEMENTATION.md)
  trace changes from the original forks. The [LibrePods comparison](ANDROID-PROTOCOL-PARITY.md)
  separates shared behavior from features that need a host app.
- [Motion](ANDROID-PROTOCOL-PARITY.md#sensor-evidence) and [stem observations](ANDROID-PROTOCOL-PARITY.md#stem-protocol-evidence)
  explain which reports the Pico uses. [Two-host checks](ANDROID-PROTOCOL-PARITY.md#checking-a-handoff-on-hardware)
  cover the physical handoff that software tests cannot confirm.
- [Earlier Game Mode measurements](CONTROL-EXTENSIONS.md#earlier-measurements)
  and [volume measurements](VOLUME-EVIDENCE.md) apply to the builds tested.
  Use the [current target and timing rules](GAME-TRANSITION.md#game-mode-receiver-target)
  when interpreting a new delay report.

## History

[Release notes](releases/) · [Transport audit](AUDIT.md) ·
[Development history](HISTORY.md) · [Validation records](archive/)
