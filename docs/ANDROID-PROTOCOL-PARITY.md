# LibrePods features on the AirPods Dongle

This guide compares the **0.2.2 Pico preview** with
[LibrePods Pixel230, `36bd93db`](https://github.com/Ripthulhu/librepods/tree/36bd93db73230db9a80fe48bd24f0927693e5b34).
The Pico talks directly to the AirPods. Use [the CLI](CLI.md) for the controls
below or NTPods for Windows audio settings and spatial playback. LibrePods
manages a phone's own Bluetooth connection independently. A phone can still
send music to the [Bluetooth relay](PHONE-TRANSPORT.md).

## AirPods firmware

For Windows, see [the CLI model list and installation guide](CLI.md#update-support)
or [NTPods firmware updates](https://github.com/Ripthulhu/ntpods/blob/dongle-only/docs/PICO-DONGLE.md#airpods-firmware).
The Pico bridges packets to the selected pair. The PC fetches and verifies
the Apple package and requests case personalization where required.

The [catalog](../tools/airpods_catalog.py) maps seven families to package,
earbud and case identifiers. Pro 3 uses `ROSE` personalization, both Pro 2
variants use `R1FW`, and the AirPods 4 and 5 variants have no personalized
case component in these mappings. The [case handler](../tools/airpods_case.py)
checks the ticket for the selected component. After transfer, the
[host](../tools/airpods_update.py) checks active versions on the same pair.
A staged image alone cannot confirm installation.

Earbuds and cases have separate installation commands. Updating a Pro 3
case can consume a pending diagnostic offer even though the stand-alone
[reader](USB-CONTROL.md#optional-primary-earbud-diagnostics) only accepts
direct earbud offers. Both operations share the Pico's
[USB update transport](USB-CONTROL.md#airpods-update-transport) resources.

## Playback and recovery

**Quiet stereo details.** The Pico adapts the
[LibrePods stereo encoder correction](https://github.com/Ripthulhu/librepods/blob/36bd93db73230db9a80fe48bd24f0927693e5b34/android/app/src/main/cpp/eld/owned_fdk_stereo.inc)
for 48 kHz, 480-sample stereo AAC-ELD at 255.2 and 256 kb/s CBR.
When a quiet tone accompanies a much stronger tone in the other ear, the
linear masking threshold can round to zero while the quieter signal still
has measurable energy. The encoder now preserves extra precision for those
sparse bands. In 0.2.1 this also covers a narrow, quiet signal opposite
loud broadband audio, including the band that spans 8 kHz. Silence and
diffuse quiet signals keep the existing path.
The [codec regression](../tools/codec_probe/README.md) checks both channel
orders, decoded levels, gaps, stronger-channel quality and live bitrate changes.
These checks measure the digital signal before it reaches the AirPods.

**Game Mode.** The default receiver target is 60 ms. The CLI can save 15, 30
or 60 ms. The running USB reserve stays at 20 ms. Neither number measures
end-to-end acoustic latency. A handoff or a pause that stops Bluetooth
can leave the receiver short of audio. The Pico restores normal buffering
(150 ms) and fills the reported shortfall before returning to Game Mode.
It checks the current stream and request before trusting a delay report.

The preview handles two failures on USB. A fresh zero on verification of a
previously accepted low target or a sustained packet deficit while the
normal buffer settles can trigger one more measurement. A single late
packet still has time to catch up. For both USB and relay, a real media
stop permits a failed normal-buffer restore to retry. Reopening only the
control channel does not restart this retry cycle. If distortion persists,
close the mic and use [Restart Audio](USB-CONTROL.md#restart-audio) during
AAC-ELD playback. It checks that a new packet starts on the same connection.

**Packet numbering.** The Pico pads ordinary PCM shortages and sends the
audio unit. An elapsed-time gap can also mean that USB has retained several
complete units. Neither condition justifies skipping RTP numbers. Retried
packets keep the same header and successful sends advance the sequence.
The Pico retains its own USB feedback, dual-core worker and radio scheduling.
See [audio continuity](AUDIO-CONTINUITY.md), [Game Mode](GAME-TRANSITION.md)
and the [earlier recovery investigation](archive/2026-12-10-game-recovery.md).

## Reconnect and head tracking

Manual connect is the default. Use `reconnect-policy auto` to reconnect a
saved pair in standby. An explicit `disconnect` holds automatic reconnect
until Connect, a button press or reboot. If the AirPods close control service 4,
the Pico retires pending work and allows only the close response on that
channel. An explicit Connect can open new controls even if media signaling
remained connected.

When the buds coordinate a swap, the old primary mapping and update session
expire. Tracking waits for a recognized primary so the host can choose its
calibration. If poses arrive without a role, the Pico refreshes notifications
after one second, then four seconds after the first accepted refresh.
A busy transmit queue defers the attempt by 250 ms. An unknown
role alone cannot overwrite a valid mapping. [Motion status](USB-CONTROL.md#motion-status)
separates incoming reports, usable samples and USB publication.

## Diagnostics

Use the following subcommands with `python tools/airpods.py`.

| Command | Scope and interpretation |
| --- | --- |
| `motion-status` | Read counters and the primary bud without starting tracking. Compare snapshots from the same boot. |
| `mic-timing` | Read the current or last high-quality mic session on this connection. The Pro 3 9B47 timing reference is 180 ticks. A spacing change alone cannot establish loss. |
| `saved-diagnostics` | Read the saved per-ear record from Pro 2, AirPods 4 ANC or Pro 3 (9B47). Completed Pro records expose component flags. AirPods 4 ANC supplies raw ANC values. The command leaves the hearing profile untouched and runs no self-check. |
| `receiver-report` | Read one pending diagnostic offer from the primary Pro 3 earbud. The CLI decodes recognized 9B47 events in memory without saving a raw file or sending completion. |
| `collect-mtic FILE.bin` | Save a validated diagnostic asset to a new private file. Only add `--finish` if you intend to acknowledge and potentially consume the offer. |
| `battery --json` | Read each component's current-session status, receipt age and revision. Status 1 means charging, 5 means Optimized Charge Limit and 6 means Optimized Battery Charging. Zero remains unknown. |

Stop playback and microphone use before reading stored reports. The
[diagnostic reader](USB-CONTROL.md#optional-primary-earbud-diagnostics)
shares the updater's storage, keeps one chunk on the Pico and validates the
assembled asset on the PC. It can miss offers available only during playback
or from the case. A missing report means the data is unavailable.

The [decoder](../tools/airpods_mtic.py) checks active and asset firmware,
event type and size. The 451-byte audio event can describe an earlier
session. Its raw words cannot establish packet loss or acoustic latency.
Battery records are separate from live charge percentage. Reported capacity
alone cannot establish battery health as a percentage.

## Hearing profiles

The USB CLI can [save and compare a profile](CLI.md#hearing-profile-backup)
for Pro 3 on 9B47. The file follows LibrePods' pair-specific format with
a CRC. Use the same pair for comparison after reconnecting. The command
is read-only. Pixel tone playback, hearing-test calibration and automated
profile writes are outside this firmware's scope.

## Temporary full charge

On Pro 3 firmware 9B47 with optimized charging enabled, `charge-to-full`
requests a four-hour exception. Leave the permanent preference enabled.
The request uses the host's current UTC time, so check the PC clock first.
Successful submission cannot confirm that the case will reach 100% or stop
the exception after one charge.
[Charging protocol evidence](https://github.com/Ripthulhu/librepods/blob/36bd93db73230db9a80fe48bd24f0927693e5b34/docs/airpods-pro3-9b47/charging-override.md)

## Stem controls and host-specific features

The dongle keeps native media controls. LibrePods' custom app actions, camera
shortcuts and scrolling need a host that can handle every delegated gesture
and restore native actions on disconnect. The Pico leaves delegation disabled.
The following [stem protocol details](https://github.com/Ripthulhu/librepods/blob/36bd93db73230db9a80fe48bd24f0927693e5b34/docs/stem-controls.md)
matter if adding a Windows consumer.

Classified events have the exact form
`04 00 04 00 19 00 event bud`, where bud 1 is left and 2 is right.

| Event | Action | Selective `0x39` bit |
| --- | --- | --- |
| `03` | Swipe up | `0x10` |
| `04` | Swipe down | `0x20` |
| `05` | Single press | `0x01` |
| `06` | Double press | `0x02` |
| `07` | Triple press | `0x04` |
| `08` | Hold | `0x08` |

The selective mask applies to both buds for a host peer. Taking over
one gesture requires handling that gesture from both buds. Delegating single
press also suppresses native double/triple fallback. Its owner must request
the full click family (`0x07`) and supply the missing actions.

To replace swipes, clear `0x39`, then set Button Send `0x05=1`. Leaving it requires `0x05=0` before restoring the current
selective mask. Any nonzero value enables Button Send, including 2. The broad mode
also owns clicks and holds, so it cannot be enabled merely to observe swipes.
LibrePods establishes `0x05=0` on a fresh accepted Pro 3 session because a
firmware reset of that field on reconnect has not been established.

A future host implementation needs an event sequence, bounded buffering,
ownership tied to the exact control session and restoration on calls,
handoff, client loss or timeout. A completed host write alone cannot confirm
the AirPods applied that policy.
