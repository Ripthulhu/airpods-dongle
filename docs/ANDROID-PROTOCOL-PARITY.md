# LibrePods features on the AirPods Dongle

The Pico and LibrePods each talk to the AirPods over a
[separate connection](PHONE-TRANSPORT.md). The original comparison used the
0.2.2 Pico preview and [LibrePods Pixel230, `36bd93db`](https://github.com/Ripthulhu/librepods/tree/36bd93db73230db9a80fe48bd24f0927693e5b34).
Links pinned to that revision document the source of a behavior. For the
current USB contract, use the [feature table](CONTROL-EXTENSIONS.md#settings-rpc-additions).

| Task | Pico and USB host |
| --- | --- |
| Track head movement | Pro 3 sends motion to the Pico. NTPods calibrates the buds and renders the Windows mix. [Motion report](USB-CONTROL.md#pose-report) |
| Read heart rate | [Feature 37](USB-CONTROL.md#heart-rate) lets the Windows dongle edition request a live reading. USB delivery is unverified. |
| Detect head gestures | The Pico has no local nod or shake actions. |
| Use an existing hearing fitting | [Guarded settings](SETTINGS-PARITY.md#hearing-transaction-details) and [read-only backup](#hearing-profiles) are separate workflows. |
| Assign custom actions | The host handles [triple presses](#stem-controls-and-host-specific-features). Other gestures remain native. |
| Check a suspected failure | [Read saved results or a receiver report](#diagnostics) before interpreting counters. |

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
packet still has time to catch up. A real media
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

### Sensor evidence

The [motion parser](../src/btstack/head_motion.c) matches the Pro 3
SensorDataWX `devmotion6` descriptor, including Apple vendor 1452,
maximum report size 191 and the complete HID descriptor. Service IDs
belong to that discovery session. The firmware does not subscribe to
other sensors simply because they use the same AACP opcode.

| Pro 3 9B47 observation | What the Pico can use |
| --- | --- |
| WX type 5 pair | Two 56-byte reports for one service with increasing positive timestamps and one shared two-byte trailer. Only the newer pose reaches the USB mailbox. Type 7 accepts one packed entry. |
| WX type 1 or 3, length-delimited field 6 containing `08 <id>` | Retire the named service, even during shutdown. A new sensor at that address must never receive the old sensor's pending stop. Other field 6 meanings remain unresolved. |
| AACP `0x55` with body `01 01 00 xx` | Preserve the raw byte in [feature 30](USB-CONTROL.md#motion-status). Its units are unknown. |

[Motion tests](../tests/head_motion_test.c) cover split packets, withdrawal,
replacement, stop and rediscovery. [Control tests](../tests/aacp_test.c)
cover the advertised byte and primary changes. The tests exercise parser
and lifecycle behavior. Actual delivery cadence requires a live host.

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

The USB CLI and NTPods can [save and compare a profile](CLI.md#hearing-profile-backup)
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

The dongle uses native media controls by default. NTPods or the CLI can
temporarily take over [triple presses on both stems](USB-CONTROL.md#triple-press-shortcuts).
Each side can use Previous Track, Hearing Aid or Conversation Awareness.
LibrePods' custom app actions, camera shortcuts and scrolling remain Android
features. See the [stem protocol details](https://github.com/Ripthulhu/librepods/blob/36bd93db73230db9a80fe48bd24f0927693e5b34/docs/stem-controls.md).

### Stem protocol evidence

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

LibrePods clears `0x39` before setting Button Send `0x05=1` for swipes.
It clears Button Send with `0x05=0` before restoring the current selective
mask. Any nonzero value enables Button Send, including 2. This broad mode
also owns clicks and holds, so it cannot passively observe swipes.
LibrePods establishes `0x05=0` on a fresh accepted Pro 3 session because a
firmware reset of that field on reconnect has not been established.

The Pico only requests the triple-press bit. It clears Button Send on Pro 3
before applying the mask and never enables broad forwarding. It drops queued
events when ownership changes and requests native behavior again when the
lease ends. A completed mask write only confirms local submission.

### Two connected hosts

The [Pro 3 firmware trace](https://github.com/Ripthulhu/librepods/blob/36bd93db73230db9a80fe48bd24f0927693e5b34/docs/airpods-pro3-9b47/evidence/implementation-opportunities/gestures/FINDINGS.md#the-mask-is-per-host-peer-not-per-bud)
shows why the returning host must reapply its mask. A nonzero write selects
that peer and clears the other peer's selection while preserving its mask.
A zero write clears the sender's selection without selecting the other peer.
The host list alone cannot establish which player should receive a press.

When a phone plays directly to the AirPods, the Pico releases its shortcuts
and ignores stale media commands. On return, NTPods checks the PC's audio
ownership before renewing delegation. Opening the shortcut settings never
requests an audio takeover.

Delegated presses arrive as AACP events. The buds normally dispatch Play,
Pause and Next separately over AVRCP. Losing a delegated press during a
switch can leave it unhandled. Replaying it on the next player would risk
changing unrelated playback.

### Checking a handoff on hardware

Use two distinguishable tracks with the phone connected directly to the
AirPods. Keep both Bluetooth connections open. Check the actual player
positions as well as which track you hear.

1. Start on PC. Pause and resume with the stem. Check that the phone stays
   paused and that one right triple press changes Conversation Awareness once.
2. Start the phone track. Pause and resume it with a single press before
   any automatic return to PC. Confirm Windows receives no media key.
3. Let PC playback return. Confirm Play and Next reach only Windows and the
   Windows triple-press assignment works again without reopening settings.
4. Repeat with a short phone sound and both players initially paused.
   Record a press that reached neither host separately from a press that
   reached the wrong one.

The Pico can discard a queued key. It cannot retract a press already sent
to Windows or instruct a directly connected phone to replay it. A USB
report showing the shortcut mask was sent cannot establish which host
received the next physical press.
