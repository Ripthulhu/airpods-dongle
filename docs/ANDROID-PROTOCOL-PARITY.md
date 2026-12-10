# LibrePods, dongle firmware and NTPods parity

## Compared source revisions

This comparison covers the 9 December 2026 checkpoints:

| Project | Source |
| --- | --- |
| Dongle starting point | [`cc1fe35`, `firmware/game-protocol-20261116`](https://github.com/Ripthulhu/airpods-dongle/commit/cc1fe358ca28e13e49d3c1a5e7a02ecb09c6a4a3) |
| LibrePods Android and protocol research | [`73f42eb`, `main`](https://github.com/Ripthulhu/librepods/tree/73f42eb2f7c440fd612980b3bdceef9b072344e5) |
| Matching Windows companion | [`93419b8`, `dongle-only`](https://github.com/Ripthulhu/ntpods/tree/93419b876d5cb438c8b589fdeff7f51cce948c96) |

The dongle starting point already contains the December audio, motion,
firmware-update and serial-diagnostic work. Comparing only the branch name's
November date would incorrectly list several existing features as missing.

The audio follow-up on 10 December also checked LibrePods
[`23963b9`](https://github.com/Ripthulhu/librepods/tree/23963b9edb260006433498cea80f08b8b966def6).
Its intervening changes do not replace the native audio recovery implementation.
The dongle's new recovery regressions and fixes are recorded in the
[10 December investigation](archive/2026-12-10-game-recovery.md).

## Ports implemented in this firmware

| Area | Change | Host impact |
| --- | --- | --- |
| Logical AACP service closure | Retire service 4 immediately on its exact six-byte close request; send only the fixed response on the captured channel, within 250 ms, then close it. | Settings, sensors, pending commands and update work cannot continue against a retired service. |
| Explicit reconnect | A new Connect intent can reopen AACP on the selected peer even while A2DP signaling remains connected. | The button and existing app Connect command can recover after a logical close. Background polling does not reopen it. |
| Battery parsing | Require exact message length and reject duplicate supported components before changing any observation. Retain raw states 5/6 separately, with per-component ages and revisions. | Report-2 still has its original layout. Only actual status-1 charging sets its charging bit. |
| Detailed battery read | Typed feature 28 returns a versioned, current-session snapshot. The CLI exposes `battery` and `battery --json`. | Existing NTPods remains compatible. Detailed DEOC/OBC presentation needs an optional companion consumer. |
| 15 ms Game Mode admission | A fresh above-target report can select the existing zero-clock-work drain path before the finite-correction limit is applied. | Valid high reports no longer fail activation solely because they exceed 500 ms of hypothetical correction. |
| RTP numbering after delayed work | Remove automatic outer-number skips from USB AAC-ELD, including when a late timer makes the source debt appear empty. | Retained and padded audio units use ordinary packet numbering; refused packets retain their identity. |
| Cancelled audio recovery | Reconcile a late accepted local Suspend on the same media transport after USB input or ownership changes. | Current playback policy can resume an already-reopened USB stream; an old request cannot override a genuine peer pause or a replaced channel. |
| Firmware RAM | Allocate the updater's 1 KiB receive ring only for an open update session, and remove padding from the command queue. | Preserve full buffer sizes and the existing 64 KiB audio runtime reserve. |

### Service closure

LibrePods' `PacketSafety.kt`, `ServiceDisconnect.kt` and `AACPManager.kt`
recognize `02 00 04 00 xx xx` as a terminal request. The final word is opaque;
the response is always `03 00 04 00 00 00`. Ordinary message dispatch must not
run first, because reconciliation can send sensor or other control writes.

The Pico revokes the active CID and readiness before invoking its teardown.
A separate closing CID permits only that response. Failed or missing send
grants, timer expiry and physical channel closure end the attempt. It does
not retry service setup after a peer-requested closure. A later explicit
Connect is a new intent and may establish a new service on the same selected
media peer.

Source: [LibrePods service-disconnect contract](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/core/src/main/kotlin/me/kavishdevar/librepods/core/bluetooth/aacp/ServiceDisconnect.kt).

### Battery states and client compatibility

Status 5 reports Optimized Charge Limit / DEOC; status 6 reports Optimized
Battery Charging / OBC. They are separate policy states. Neither alone proves
current charging, the configured target percentage, or completion of a full
charge. Status zero remains unknown because the current fork's evidence does
not support interpreting it as universally full. Raw unknown values remain
available for diagnostics.

Feature 28 preserves the current AACP session and each component's receipt
history. It does not merge nearby BLE observations or refresh a component's age
when another component reports. See the [wire layout](CONTROL-EXTENSIONS.md#detailed-battery-state)
and [CLI](CLI.md).

NTPods' current `dongle_protocol.rs` requires reserved report-2 bytes to be
zero. The extension therefore uses a separate typed request. A future NTPods
consumer should treat unsupported as an older-firmware capability result,
bind observations to the selected pair and control session, and retain the
existing battery-age rules. It should not fail ordinary controls if this
optional read is unavailable. The shared generated Rust layout is available
in `protocol/generated/dongle_control_protocol.rs`; updating client bindings
also requires reviewing its AACP conformance-vector expectations.

For that companion change, `aap.rs::parse_battery()` still accepts trailing
bytes and duplicate recognized components and treats status 5 as charging.
Its duplicate check must include headphone component 1 as well as right 2,
left 4 and case 8. `battery_ble.rs` also has a status-5 charging assertion to
update. Preserve its existing historical percentages and timestamps when a
new observation reports a component unavailable; store raw policy state
separately.

The companion's typed-layout test currently skips unknown layouts. Add an
explicit `battery_state` production-decoder arm and coverage assertion when
syncing the vectors. Its fake dongle worker also needs feature 28 responses.
Exercise the 44-byte response across the existing 42-byte RPC fragment
boundary, unsupported older firmware, malformed data and session replacement.
Changing only the generated bindings would not test those behaviors.

Sources: [LibrePods battery parser](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/core/src/main/kotlin/me/kavishdevar/librepods/core/bluetooth/aacp/packet/BatteryInfoPacket.kt),
[NTPods report-2 parser](https://github.com/Ripthulhu/ntpods/blob/93419b876d5cb438c8b589fdeff7f51cce948c96/windows/daemon/src/dongle_protocol.rs).

### Audio timing

The 15 ms receiver mode leaves above-target draining to the AirPods while
continuing to send 480-frame units at the ordinary 10 ms cadence. A high,
fresh report does not ask the Pico to perform a large clock correction. The
500 ms limit remains on paths that actually request finite clock work,
including the 60 ms comparison and normal-buffer restoration. Receipt
freshness, invalid-value rejection and transition deadlines remain in force.

The first RTP guard rejected an inferred gap when the source clock already
owed a complete retained unit. A second reproducer showed that this check
still trusted a stale timer snapshot: USB could retain several complete units
while the recorded debt appeared empty. The follow-up removes automatic
outer-number skips. A previously refused packet retains its chosen header
across retry, and accepted units advance ordinary RTP numbering.

LibrePods' natural correction requires a positively observed ordinary PCM
shortage with no retained partial, staged or deferred work. That premise does
not transfer directly to this firmware. The Pico pads ordinary PCM shortages
and emits an audio unit, so adding a shortage receipt would risk counting
already-sent audio time again. The explicit pinned-SDK skip API remains tested,
but production playback does not infer a skip from elapsed wall time.

The pinned-SDK pipeline tests inject delayed work while USB input continues,
then verify original sample order, consecutive Apple audio counters and media
timestamps, and outer RTP continuity over subsequent packets. These are host
regressions, not measured acoustic latency or new listening results.

Source: [LibrePods AAC-ELD recovery findings](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/AAC-ELD-RECOVERY-FOLLOWUP.md).
Dongle details: [Game Mode](GAME-TRANSITION.md) and
[RTP handling](AUDIO-CONTINUITY.md#rtp-numbering-after-a-usb-audio-source-delay).

### Firmware memory budget

The first ARM build linked successfully but failed the existing codec heap
gate. The firmware now retains only updater bookkeeping while no update
session is open. An accepted session allocates its full 1 KiB receive ring;
allocation failure releases the ATT storage lease without publishing a token
or active session. Terminal cancellation releases the ring, while recoverable
request errors preserve the valid session. Its eight-packet queue and wire
limits are unchanged.

The main loop also checks updater retirement before microphone and phone
codec preparation when audio intent is already visible. This is prompt
cleanup, not a guarantee that every retained codec allocation is absent
during an update. The 64 KiB reserve for other runtime use remains unchanged.
Separating the command queue's pointers and lengths removes another 16 bytes
of ARM structure padding without reducing its eight entries or 16-bit lengths.
Both motion configurations must still pass the actual linked-firmware probe.

## Features requiring coordinated firmware and companion work

### Custom stem actions and scrolling

LibrePods now has one owner for default actions, foreground-app overrides,
camera shutter actions and swipe scrolling. Its custom-action eligibility
requires the local audio route and no call; playback need not be active.
Its new end-to-end swipe scrolling remains experimental pending phone testing.
The dongle already forwards native AVRCP media controls without a playback
requirement. Its existing native press/hold preferences are different from
LibrePods' new host-owned classified gestures.

Classified events have the exact form
`04 00 04 00 19 00 event bud`, with bud 1 left and 2 right:

| Event | Action | Selective `0x39` bit |
| --- | --- | --- |
| `03` | Swipe up | `0x10` |
| `04` | Swipe down | `0x20` |
| `05` | Single press | `0x01` |
| `06` | Double press | `0x02` |
| `07` | Triple press | `0x04` |
| `08` | Hold | `0x08` |

The selective mask belongs to a host peer, not an individual bud. Taking over
one gesture requires handling that gesture from both buds. Delegating single
press also suppresses native double/triple fallback; its owner must request
the full click family (`0x07`) and supply the missing actions.

Swipe replacement requires a broader transition: clear `0x39`, then set Button
Send `0x05=1`. Leaving it requires `0x05=0` before restoring the current
selective mask. Button Send is zero/nonzero: value 2 enables it. The broad mode
also owns clicks and holds, so it cannot be enabled merely to observe swipes.
LibrePods establishes `0x05=0` on a fresh accepted Pro 3 session because a
firmware reset of that field on reconnect has not been established.

A complete dongle/NTPods port needs the following pieces together:

1. A single firmware owner for both control words, tied to the exact accepted
   service, audio owner, client and bounded lease.
2. A versioned host event path with sequence/session identifiers, bounded
   buffering, explicit overflow handling and a way to retire stale events.
3. Windows mappings and both-bud fallback actions for every delegated family;
   broad swipe ownership must include holds and the existing call behavior.
4. Restoration on host loss, lease expiry, calls, audio handoff or a new
   connection. Peer service-close still permits only its close response.
5. Session-bound partial-write progress: do not publish an executable mapping
   until all required writes for the intended policy have completed on that
   session, and do not let an old connection retire a new owner's plan.
   Successful submission is not an accessory readback acknowledgment.

Android accessibility and camera code cannot execute on the Pico. NTPods needs
its own Windows action implementation and settings. This firmware does not
silently enable delegation without those consumers.

Sources: [stem controls](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/docs/stem-controls.md),
[session owner](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/core/src/main/kotlin/me/kavishdevar/librepods/core/devices/StemGestureSession.kt),
[gesture policy](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/core/src/main/kotlin/me/kavishdevar/librepods/core/devices/StemGestures.kt).

### Temporary full charge

LibrePods Pixel224 adds a four-hour request for exact AirPods Pro 3 firmware
`9B47`. Its ordered writes are current UTC clock `0x1B`, a version-1 OBC
prediction-clear message under custom selector `0x20000`, then the `0x59`
DEOC start/end window in little-endian u64 Unix seconds. The permanent
`0x3B` preference stays enabled. A nonzero start and non-wrapping u32 firmware
comparison clock are required.

The actual 9B47 policy routine requested 100% in bounded instruction replay.
Physical charging to 100%, closed-case behavior and natural expiry still need
device validation. The exception is timed, not proven to end after one charge.

A port needs exact current-session firmware metadata, a live enabled `0x3B`
baseline, real host wall time, ordered ownership through all three writes and
partial-result reporting. Pico uptime is not calendar time. The current raw
transport allowlist deliberately does not admit the two new policy writes;
adding them without that workflow would lose these constraints.

Source: [charging-override findings and implementation contract](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/docs/airpods-pro3-9b47/charging-override.md).

### Audio telemetry and battery-health assets

LibrePods decodes supported Pro 3 battery-health MTIC records into
per-component cycle counts, reported capacity, charging duration and
historical temperatures, plus the case's wireless-charging share. These
fields are separate from present charge percentage and DEOC/OBC policy
status. Decoding requires an exact model, event and payload layout. Missing
fields remain unavailable; bud side comes from the record rather than the
current primary relay. NTPods still needs this collector, decoder and
presentation. Reported capacity alone does not establish a health percentage.

LibrePods adds bounded MTIC asset retention and audio-diagnostic decoding.
The reviewed audio event `0x00110001` has a specific 451-byte layout. Unknown
records must remain bounded and retain their source/session metadata; missing
matching records must not be presented as zero audio errors. Its PLC/GAP
statistics do not measure host-to-ear acoustic latency.

The dongle already has UARP update transport, cached playback/radio statistics
and bounded PCM/AAC-ELD inspection. That is not equivalent to an MTIC asset
collector. A host-side incremental reader can reuse the existing bridge
without copying Android's 128 KiB per-asset and 1 MiB archive caps into Pico
RAM. Keep per-packet parsing/logging out of the realtime sender. The current
bridge requires idle audio, which matters when collecting stream-end offers.

Sources: [battery-health layouts](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/core/src/main/kotlin/me/kavishdevar/librepods/core/bluetooth/aacp/MticBatteryHealth.kt),
[per-component health state](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/core/src/main/kotlin/me/kavishdevar/librepods/core/data/apple/BatteryHealth.kt),
[normal-session collection](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/PROTOCOL.md),
[audio telemetry enablement](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/docs/airpods-pro3-9b47/audio-enablement.md).

### Charging-case firmware updates

The dongle already has the UARP bridge and host CLI for updating the two
Pro 3 earbuds, A3063/A3064. LibrePods additionally implements A3122 case-only
updating, including Apple's personalization/signing exchange and a fresh
case active-version check. The documented Android run confirmed a case
upgrade from 8B41 to 9B47 after reconnecting; this is evidence for that
workflow, not a validation of a future dongle port.

The dongle CLI can report the case version but does not install its firmware.
Porting the case's ROSE/STFW flow and presenting the updater in NTPods remain
separate work. The case requests selected byte ranges, and receipt of a
signing challenge or an accepted install request does not establish that the
target build is installed. Preserve the active-version recheck.

Sources: [LibrePods update workflow](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/README.md#airpods-firmware-updates),
[case transfer, signing and verification](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/android/PROTOCOL.md),
[current dongle updater](../tools/airpods_update.py) and [CLI limits](CLI.md).

## Firmware research that is not a completed feature

The latest LibrePods evidence does not establish a universal tabletop
keep-awake override. The traced TABLETOP policy can stop optical scanning and
set the IED acceleration client's interval to zero. Starting statistics,
reading state or publishing a hint does not establish an override of that
policy. Raw stem traces from separate active-bud sessions do not prove
simultaneous two-bud or persistent out-of-ear delivery.

Keep that limitation separate from the implemented removal of a playback
requirement in Android's action policy. No synthetic in-ear state or silent
playback workaround is enabled by this port.

Source: [IED diagnostics and sampling boundaries](https://github.com/Ripthulhu/librepods/blob/73f42eb2f7c440fd612980b3bdceef9b072344e5/docs/airpods-pro3-9b47/ied-diagnostics.md).

## Transport-specific behavior retained

The Pico's USB feedback, PCM reserve, RP2350 worker model and CYW43 radio
policy remain its own. Pixel native FMQ recovery, Xposed hooks, controller
identity checks and Android UI fixes are not Pico implementations.
The normal source-feature mask stays `FF`; Android's mask and its explicit
hearing capability are not copied as unverified dongle announcements.

Existing service-4 version negotiation, finite fallback, ATT UUID discovery,
hearing-fitting preservation and model/report-gated settings remain in force.
The microphone's decoded PCM rate and its output routing remain distinct from
the AACP compressed-stream command fields. Android description changes do not
justify changing the Pico's decoded sample rate.

Before a firmware release, run the native suite, pinned-SDK RTP checks and
both motion-enabled and motion-disabled ARM builds. Hardware follow-up should
cover service-close recovery through Connect, charging-policy reports, Game
Mode On/Off, delayed USB work and existing native stems with playback paused.
