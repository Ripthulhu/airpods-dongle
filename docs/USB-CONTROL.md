# USB controls, version 1

Start with the [vendor collection](#companion-collection), then read
[status](#status-report). Report 2 handles [basic commands](#command-report).
Report 3 carries [settings transactions](#settings-transport) and
[typed features](CONTROL-EXTENSIONS.md). The [machine-readable spec](../protocol/dongle-protocol.json)
defines opcodes, capabilities, byte offsets and model-specific settings.

| Task | Reference |
| --- | --- |
| Read or adjust settings | [Transaction and paging](#settings-transport), [cached reports](#cached-reports), [hearing records](SETTINGS-PARITY.md#hearing-transaction-details) |
| Identify a bud and read poses | [Head tracking](#head-tracking-preview), [primary role](#primary-earbud-status), [motion counters](#motion-status) |
| Request a live reading | [Heart rate](#heart-rate) |
| Track volume and playback | [Stem volume](#stem-volume), [Game Mode](CONTROL-EXTENSIONS.md#game-mode), [receiver buffer](CONTROL-EXTENSIONS.md#game-mode-receiver-buffer), [Restart Audio](#restart-audio) |
| Handle gestures and proximity | [Triple-press lease](#triple-press-shortcuts), [earbud and case signals](#find-nearby) |
| Change firmware | [Enter the Pico bootloader](#usb-bootloader-entry) or [transfer an AirPods update](#airpods-update-transport) |
| Inspect a connection | [Primary earbud diagnostics](#optional-primary-earbud-diagnostics), [microphone timing](#microphone-timing) |
| Check charging | [Battery status](CONTROL-EXTENSIONS.md#detailed-battery-state), [four-hour request](#four-hour-charge-request) |

Audio and the microphone use the Windows USB Audio 2 driver. Media keys use HID.
NTPods opens a separate vendor HID collection on the same interface without
starting Bluetooth, audio or the microphone. CDC carries diagnostics and
[bulk update data](#airpods-update-transport). USB needs no custom Windows driver.

The [AirPods CLI](CLI.md) exposes named `status`, `settings`, `get`, `set` and
`help` commands over this same interface. It shares the host HID transport with
the diagnostic tools and confirms setting writes through fresh device reports.

All USB clients for one dongle share a basic command receipt on report 2 and
a paged settings transaction on report 3. On Windows, NTPods and the CLI
acquire the named mutex `Local\NTPods.DongleRpc.<UPPERCASE_USB_SERIAL>` before
reading the target and current sequence for submission. They hold it through
the matching basic receipt or the final settings response page. Each report
has its own sequence counter. The Linux CLI uses an exclusive
`flock` on the selected hidraw device for the same interval. A Game Mode
switch can then wait for a background status read to finish. Once the device
accepts the switch, confirmation uses read-only requests.

## Companion collection

Identify the collection by usage page `FF31`, usage `0001`, feature report length
64 and the `APDG` version handshake. Audio mode uses `CAFE:4015`. Control-only
mode uses `CAFE:4005` while the AirPods audio link is down. Match the USB
serial as well as the interface, especially after
re-enumeration. With multiple boards, pass `--serial` to the CLI. Keep
commands off the consumer-key collection.

All offsets include HID report ID 2 at byte 0. Integer fields are little-endian.
Both directions have bytes 1–4 `APDG`, byte 5 version 1 and byte 6 length 64.
Unknown versions, malformed lengths and nonzero reserved command bytes are
rejected. GetFeature reads a cached snapshot; SetFeature queues at most one
command. Bluetooth work runs on core 0, outside the USB interrupt.

## Status report

| Offset | Meaning |
|---|---|
| 7 | Flags: A2DP connected (1), AACP ready (2), streaming (4), microphone active (16), USB playback (64). Legacy phone flags 8 and 32 are reserved. |
| 8–11 | Connection generation; changes on selected pair, AACP session or USB session change |
| 12–17 | Selected AirPods address, normal display order; zero if none |
| 18 | Reported listening mode: 0 unknown, 1 off, 2 ANC, 3 transparency, 4 adaptive |
| 19–21 | Left, right, case battery percent; 255 unknown |
| 22 | Charging flags: left 1, right 2, case 4 |
| 23 | Output codec: 0 unknown, 1 SBC, 2 AAC, 3 AAC-ELD |
| 24–35 | Three independent battery ages in milliseconds; known ages saturate at FFFFFFFE, FFFFFFFF unknown |
| 36–39 | Last command sequence |
| 40 | Result: 0 none, 1 accepted, 2 busy, 3 stale target, 4 unsupported, 5 disconnected, 6 malformed |
| 41 | Last command opcode; 0 for an invalid opcode |
| 42–43 | Capabilities: pair/reconnect (1), confirmed noise-control support (2), reserved for legacy phone pairing (4), settings transport (8), typed feature RPC (16), settings workflow lease (32), battery observation flags (64), USB host volume authority (128), active-audio runtime update (256), explicit routing handover (512), USB AirPods update transport (1024), [USB presentation bits](#usb-presentation-bits) (2048–32768) |
| 44 | With capability 64: component present mask, left 1, right 2, case 4 |
| 45 | With capability 64: components observed through case BLE association, same bit order |
| 46–63 | Reserved zero |

Standard and diagnostic builds leave phone connection and pairing flags
(8 and 32) and capability 4 clear. They return unsupported for report 2
opcode 4 (phone pairing, result 4) and report 3 typed feature 15 (phone
input counters, error 7). The IDs remain reserved. Use [routing features
20 and 21](CONTROL-EXTENSIONS.md#explicit-routing-handover) for a phone
connected directly to the AirPods.

Acceptance means queued/performed locally, not device readback. In particular,
ANC remains its last reported value until the AirPods report a new value.
Battery slots omitted from a report retain their independent age. Session changes
clear connected readback. Selected-pair case observations can survive same-peer
AACP loss; changing pair or key clears them. No raw addresses or HID paths need
to appear in the UI.

Firmware 0.1.11 adds capability 64. Updated apps must use its presence mask:
an absent component may retain a percentage and its original age, with presence
and charging cleared. Older firmware keeps the original interpretation. Case
provenance means keyed layout association, not IRK-resolved or authenticated
identity. It must never authorize audio, pairing, ear actions or finder results.
See [case BLE observations](CONTROL-EXTENSIONS.md#case-ble-battery-observations).

### USB presentation bits

Read these bits on each USB status poll. Ignore unknown bits. Neither the HID
report size nor the settings format changes.

| Bit | Meaning |
| --- | --- |
| `0x0800` | Case lid events supported for the selected AirPods Pro 3 pair, with its identity key in RAM |
| `0x1000` | A fresh lid opening was observed |
| `0x2000` | A fresh lid closure was observed |
| `0x4000` | Conversation Awareness requests lower volume on the current audio route, reported over USB |
| `0x8000` | Alternates on successive openings of the selected case, only valid with `0x0800` and `0x1000` |

With `0x0800` set, at most one lid event bit stays set for up to 1,500 ms.
Show the event once. Neither bit means no recent event, so an expired open
must not be treated as a close. The first valid observation counts. Repeated
opens count again after an intervening close, a new opening counter or at
least 30 seconds without a valid lid observation. Battery changes alone do
not extend an event. From 0.2.0, a change in `0x8000` while open means a new
opening even if the close was missed. Compare consecutive open reports for
the same pair only. Older firmware always leaves this bit clear.

The dongle checks a Pro 3 bud proximity advertisement against the selected
pair's identity key and requires at least one bud reported in the case. The
separate case battery advertisement and byte 45 carry no usable lid event.
The key survives a control disconnect for the same pair, but must be learned
again after reboot. [Playback in either mode](GAME-TRANSITION.md#background-case-scanning)
and microphone use pause scanning, so the Pico can miss events. Use these bits
for display only.

## Command report

Byte 7 selects the command. Use 1 to reconnect the selected AirPods, 2 to
start AirPods discovery and pairing, or 3 to change listening mode.
Bytes 8–17 must match the fresh status generation and selected address.
Bytes 18–21 hold a nonzero increasing command sequence (wrap skips zero), byte 22 the argument, and 23–63
are zero. Only opcode 3 uses an argument: 2 ANC or 3 transparency. Other modes
are not exposed by this report.

Only one command may be outstanding. The host waits for the matching sequence
and opcode on the same USB session, with a two-second deadline, and does not retry a timed-out
command. Repeated sequences cannot execute twice. USB removal/suspend clears
queued commands. Pairing remains explicit; status polling never acquires audio.
Reconnect and pairing may change the generation before the receipt is read;
receipts survive those changes, while commands still require a fresh target.
USB reset starts a new sequence session. Old/repeated sequences are ignored.

## Settings transport

Feature report ID 3 in the same vendor collection carries Hearing Aid, Media
Assist, complete hearing-profile edits, saved hardware checks, read-only hearing
metadata and guarded in-case self-checks. Typed feature requests also provide
device settings, output profiles, guarded Game Mode, performance readings and a
selected-pair nearby finder. [Control extensions](CONTROL-EXTENSIONS.md) defines
their payloads. Dongle state remains separate from the PC Bluetooth connection.
Motion uses its own [HID input report](#head-tracking-preview). Use [routing
features 20 and 21](CONTROL-EXTENSIONS.md#explicit-routing-handover) for audio handoff.

| Offset | Meaning |
|---|---|
| 0–6 | Report ID 3, `APDG`, version 1, length 64 |
| 7 | Operation: ATT (1), AACP (2), cached report (3), select response page (4), cancel (5), commit (6), typed feature (7) |
| 8–11 | Connection generation from report 2 |
| 12–15 | Nonzero increasing transaction sequence; wrap skips zero |
| 16–17 | Total payload length, at most 512 bytes |
| 18–19 | Fragment/page offset |
| 20 | Payload length in this report, at most 42 bytes |
| 21 | Request: zero. Response phase: idle (0), assembling (1), running (2), complete (3), failed (4) |
| 22–63 | Payload, followed by zero padding |

Operations 1–3 and 7 upload contiguous fragments with the same operation, target,
sequence and total length. Assembly responses report the received byte count
as their offset, with no payload. Identical repeated fragments are harmless;
changed overlaps and gaps fail. Nothing reaches Bluetooth until a separate
commit with zero total, offset and payload. Repeated commits cannot replay writes.

Except for [heart rate](#heart-rate), a completed response remains unchanged
until the next transaction. Read its pages
using operation 4 with the same sequence and generation, the desired offset,
and zero total/payload length. Response operation remains the original operation.
Failure responses contain one byte: malformed (1), busy (2), stale (3),
disconnected (4), timeout (5), transport failure (6), unsupported (7) or cancelled (8).
Malformed new requests may be ignored; hosts must bound their waits.

Cancel uses the same sequence and generation with zero total, offset and payload.
It discards pending work, including an unsent typed setting write, and closes ATT;
it cannot undo a write already sent or stop a physical self-check. A valid workflow
lease remains available for mode-restoration cleanup; the app releases it when
the whole action ends. USB loss or a generation change clears both.
Only one ATT/AACP transaction can run at a time. A competing commit
returns busy. The Pico offers no phone RFCOMM control service.
Assembly and execution have a 3.5-second firmware watchdog. ATT, raw AACP and
typed setting sends have three-second deadlines. Typed writes remain running
until sent locally, then require separate device readback. Client/session ownership,
microphone restrictions and deadlines are rechecked before every radio send,
including retries. ATT closes its channel on failure so a late response cannot
satisfy a later request. NTPods never retries a write after an uncertain result.

Raw ATT/AACP transactions require a settings workflow lease. Acquire it before
reading an edit's baseline and retain it through writes, readback and mode cleanup.
Capability 32 and [typed subcommand 10](CONTROL-EXTENSIONS.md#settings-workflow-lease)
define the handshake. Cached reports remain readable without a lease. Apps must
fail closed if firmware lacks this capability; an unlocked edit is not a fallback.

### Hearing records and checks

ATT opens Basic-mode PSM `001F` on the selected, encrypted Classic link. It
does not create another radio connection. Firmware bounds packet types and
sizes; NTPods validates characteristic discovery, known layouts and settings.
The host binds requests to the exact USB session and connection generation.
Reconnect or unplug invalidates queued commands. Competing pairing/control
commands cannot interrupt a settings transaction. Microphone use blocks raw
ATT/AACP requests and typed device-setting writes; cached diagnostics remain
readable, and finder scanning pauses until capture ends.

Profile edits preserve the complete original record and verify device readback.
Mode changes require AACP report revisions newer than the pre-write baseline,
not USB acceptance or host timing estimates. If the firmware does not report a
changed mode after a notification request, NTPods returns an
unconfirmed result and requires a reconnect/read; it does not reopen AACP
automatically. This behavior needs hardware verification.

Reading saved checks or hearing metadata never runs a test or changes the clock.
Starting a self-check requires explicit confirmation, fresh reports that both
buds are in the case, idle playback/recording and the known
Pro 3 model/firmware combination. Firmware rechecks fresh in-case reports and
idle audio at the actual send, including retries. This extra guard covers the
single-byte ATT Write Request (`12`, value `31`) used by the self-check command.
Cancellation stops waiting only. Model-specific guards match NTPods; raw
calibration data is not a calibrated hearing test.

See [hearing transactions](SETTINGS-PARITY.md#hearing-transaction-details) for
record sizes, enrollment and readback rules.

### Cached reports

Use operation 3 with one slot byte. An empty response means unknown.

| Slot | Report |
| --- | --- |
| 1 | Model and firmware |
| 2 | Hearing Aid `09/2C` |
| 3 | Assistance gate `09/33` |
| 4 | PME `53` subtype 2 |
| 5 | Ear state `06` |
| 6 | [Legacy settings snapshot](CONTROL-EXTENSIONS.md#settings-snapshot-and-eq) |
| 7 | [Validated EQ](CONTROL-EXTENSIONS.md#settings-snapshot-and-eq) since 0.1.64 |
| 8 | Case Information v3 `0x0023` |
| 9 | Hearing support `09/3D`, USB only |

Except for slot 6, responses start with age in milliseconds (`u32`) and report
revision (`u32`) followed by the AACP packet. For slots 1–5, the revision advances
on every matching report, including an identical or malformed replacement, and
resets with the connection session. Oversized replacements clear the slot;
bounded malformed packets reach the host parser and clear its known state.
The cache excludes microphone and sensor payloads. An absent or malformed
EQ report leaves slot 7 unknown.

Slot 8 carries 31 bytes. Invalid reports leave the last valid report intact for
the current control session. The cache clears when that session ends. To
refresh it on a recognized AirPods Pro 3 pair, use the existing settings
workflow lease and send the six-byte AACP request `04 00 04 00 22 00`, then
read slot 8 until its revision changes. The case version comes from this
report, independently of the earbuds' version in slot 1. Run
`python tools/airpods.py case-firmware` to perform the read.

Slot 9 is read-only and bound to the current session. `hearing-backup`
stores the reported bytes with the other settings. Missing support stays
absent. No raw or scalar support write is permitted.

The dongle uses slot 5 for [Automatic Ear Detection](SETTINGS-PARITY.md#conversation-awareness-and-automatic-ear-detection).
It sends USB Consumer Pause on ear removal. Reinsertion can send
Play only after its own Pause was delivered and playback went idle.
Connecting the buds alone does not start playback.

## Heart rate

USB feature 37 is experimental. It requires a build with
`AIRPODS_HEAD_TRACKING` enabled and a connected AirPods Pro 3 pair running
9-series firmware. Live delivery on a Pico remains unverified. Use
[report 3, operation 7](#settings-transport) for each request. Check the
selected board, address and connection generation before acting.

Send exactly ten bytes in little-endian order,
`[37, action:u8, control_session:u32, owner:u32]`. Use a fresh nonzero
owner for each explicit start and keep it for that view. It distinguishes
requests on a shared HID interface. It does not authenticate a client.

| Action | Request | Result |
| --- | --- | --- |
| Probe (0) | Zero session and owner | Check support and read the control session without activating or renewing anything. |
| Start (1) | Current nonzero session and new owner | Acquire an idle lease for 2,500 ms. A successful start contains no reading. |
| Renew (2) | Same session and owner | Extend a live lease for 2,500 ms and request the latest reading. An expired lease cannot restart. |
| Stop (3) | Same session and owner | Release the lease and discard the reading. |

Read the complete 20-byte reply once, without paging. A consumed reply
becomes stale. An unread reply expires after 2,500 ms or when the session
ends. Offsets start at the first response payload byte.

| Offset | Meaning |
| --- | --- |
| 0–1 | Version 1, length 20 |
| 2 | Flags (supported 1, active 2, valid reading 4) |
| 3 | Beats per minute, 30–220 when valid |
| 4, 8 | Control session and owner, each u32 |
| 12, 16 | Sample sequence and age in milliseconds, each u32 |

Probe and Stop report only support and the session. Hide the control if
the supported flag is absent or Probe fails. Start and Renew require
both supported and active flags and the matching owner. Only Renew can
return a valid reading, with a nonzero sequence and age below 2,500 ms.
Discard expired values even when the lease is active. Repeated sequences
do not refresh the sample. Reject unknown flags or nonzero unused fields.

The PC must own audio and the primary bud must be known. Playback may be
paused. Stop head tracking and microphone use first. A settings workflow
lease blocks Start and Renew. A call, an update or a change of primary,
audio owner or connection ends the request.
The Pico allows 12 seconds for setup. Once streaming starts, 12 seconds
without a valid sample ends the lease even if the client keeps renewing.
Send Stop when leaving the view. Require a new user action to start again.

The Pico requests a one-second interval on command service 84. It accepts
samples only from the service that announced the matching `HeartRate` descriptor.
In [Pro 3 9A348 captures](https://github.com/Ripthulhu/ntpods/blob/dongle-only/docs/research/MACOS-CASE-CAPTURE-2026-10-12.md#sensor-descriptions),
service 19 was `HostLibHID` and 20 was `HeartRate`. Those declarations
do not establish that command 84 alone produces readings. Stop clears the
local sample immediately. Radio cleanup is best effort on the same link.
The settings cache and phone relay carry no samples.

## Head tracking preview

Release builds enable AirPods Pro 3 motion over USB HID with `-DAIRPODS_HEAD_TRACKING=ON`.
On the audio personality (`CAFE:4015`, USB device revision `0x0102`), find the
vendor HID collection with usage page `0xFF31` and usage `0x01`. Match its USB
serial to the dongle selected for playback. Motion is nested under that
collection at usage `0x03`, keeping the legacy HID collection list and stereo
UAC2 formats. Linux sees one hidraw device per dongle. The control-only
personality does not expose motion.

1. Send HID feature report `[0x05, hz]` with 30, 50 or 100 Hz. Renew once
   per second. The lease expires after three seconds without renewal.
2. Read input report `0x04`. GET on report 5 returns the requested rate.
   [Feature 30](#motion-status) gives the applied request. Use the AirPods'
   sample timestamps to measure the delivered rate.
3. Send `[0x05, 0]` to stop. USB suspend or detach also cancels the lease.

Game Mode caps the stream at 50 Hz for all three receiver targets until
normal buffering returns. A local build with
`-DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=OFF` uses a 30 Hz cap. A 30 Hz
request stays at 30 Hz in either build. A change to the requested rate
discards pending motion. A change to the cap updates the stream in place.

### Pose report

Report `0x04` is 51 bytes including the ID. Offsets below start **after**
the ID. Integers are little-endian and vectors keep the bud's raw axis order.
The Pico publishes the newest valid pose for the active bud in each batch.
Older revision `0x0101` used input ID `0x01` and feature ID `0x02` on a
separate interface with usage `0x03`.

| Payload offset | Size | Field |
| --- | ---: | --- |
| 0 | 1 | Protocol version `1` |
| 1 | 1 | Flags, bit 0 marks that the device counter is present |
| 2 | 4 | AACP bud role bytes, first byte `1` left primary or `2` right primary |
| 6 | 4 | Source generation, unsigned |
| 10 | 4 | Dongle arrival time in milliseconds since boot, wrapping unsigned |
| 14 | 8 | AirPods timestamp in nanoseconds, unsigned |
| 22 | 4 | AirPods sample counter when present, otherwise zero |
| 26 | 6 | Three signed 16-bit attitude values in Q15 |
| 32 | 6 | Three signed 16-bit raw gyro values |
| 38 | 6 | Three signed 16-bit raw user-acceleration values |
| 44 | 6 | Three signed 16-bit raw gravity values |

Treat a generation change as a discontinuity. Use the AirPods timestamp to
track sample spacing and a host monotonic clock to detect when reports stop.
The dongle queues only the newest sample and discards it after 100 ms.
An accepted live rate change drops partial and queued reports. A continuing
sensor clock keeps the same generation. The first reports may arrive late,
up to the three-second watchdog. The first non-placeholder report opens a
250 ms window to detect a reset. A reset requires two nonzero attitudes
more than 250 ms behind the previous clock, advancing by 1–100 ms and
received within 100 ms of each other. Only the second starts a generation.
For three seconds after that reset the Pico rejects jumps ahead of elapsed
time by more than 250 ms so a trailing old report cannot freeze tracking.
The Windows renderer owns pose calibration, recentering and HRTF processing.
On Windows, NTPods takes the surround mix from Steam Streaming Speakers and
renders it to the dongle’s stereo endpoint.
[Windows setup](https://github.com/Ripthulhu/ntpods/blob/dongle-only/docs/PICO-DONGLE.md#spatial-audio)

### Primary earbud status

USB typed feature `[34]` works with or without head tracking. Its 12-byte
reply contains version 1, the primary earbud (0 unknown, 1 left, 2 right),
two reserved zero bytes, the role revision and the AACP control session.
Both counters are little-endian u32 values. For per-ear reads, require a
known role and compare both counters before and after the operation.
A switch away and back invalidates the result even if the final side matches.

### Motion status

USB typed feature `[30]` reads a snapshot without starting a subscription.
It requires head tracking in the build and a ready AACP control channel.
The [motion_status layout](../protocol/dongle-protocol.json) defines the
32-byte reply.

| Offset | Meaning |
| --- | --- |
| 0–2 | Version 1, primary (0 unknown, 1 left, 2 right), motion service ID (0 unknown) |
| 3 | Stage (0 stopped, 1 starting, 2 running, 3 or 4 stopping) |
| 4 | Applied request in Hz, zero outside stage 2 |
| 5–7 | Advertised-valid flag, raw advertised byte, reserved zero |
| 8, 12, 16 | Little-endian u32 motion generation, received envelopes, accepted samples |
| 20, 24, 28 | Little-endian u32 USB mailbox updates, samples withheld for missing primary, AACP control session |

Compare wrapping counters within a boot. A newer pose can replace a mailbox
update before the host receives it. When a stop completes without an active
lease, service, stage and applied rate all read zero. The primary can remain
known. The next lease requires fresh discovery.

If the buds withdraw or reassign the mapped service, the Pico drops the
pending pose and cancels outstanding sensor commands to the old address.
An active lease uses a validated replacement or resumes discovery. Discard
old pose state when the generation changes, even if the primary is unchanged.

Only the exact AACP `0x55` v1 body `01 01 00 xx` supplies the advertised
value. Its units are unverified. It cannot change the active request.

### Role changes and recovery

Once it owns audio and finds the motion service, the Pico can start the
sensor while waiting for the primary. The first recognized role preserves
the service. The next fresh pose carries the confirmed role. A change of
primary requires fresh discovery. Microphone use suspends motion. A phone
takeover drops the pending pose and stops sensor commands. On return the
Pico discovers the service again. If tracking was active, it clears the FIFO
and reporting interval before requesting fresh samples.

After three seconds without a valid report, the Pico restarts motion. A
silent sensor then triggers discovery. Continuing reports with invalid
timestamps keep the subscription open for a fresh timestamp. After three
unanswered discovery requests the Pico probes every ten seconds while the
host keeps its lease. The Game Mode cap still applies.

Unknown `0x08` selectors leave a trusted physical mapping intact. For a live motion
lease with valid samples but no role, the dongle attempts the existing
notification subscription after one second and once more four seconds
after the first accepted refresh. A local refusal delays the next attempt
by 250 ms without consuming either refresh. A coordinated swap
boundary (`0x47` or `0x48`) retires the old mapping and any current UARP
session. The dongle waits for a fresh recognized role before publishing
poses, starting a charge override or permitting UARP. It sends no simulated swap acknowledgements.

### Serial motion diagnostics

The serial `w` command includes a `[MOTION_WORK]` row. Compare two readings
from the same boot. `rx_calls` counts Bluetooth callbacks including fragments,
`envelopes` counts completed envelopes, and `poses` counts fresh samples
accepted by the parser. `queued` counts updates to the newest-pose USB
mailbox. `submitted` and `completed` count HID transfers accepted and
completed by TinyUSB. Several mailbox updates can share one transfer.
`primary=0` means the dongle is waiting for a bud identity before publishing.
`rate_hz` is the applied request. Use the timestamps in Windows input reports
to measure the delivered rate.

`[MOTION_PARSE]` counts rejected envelopes by reason. If `invalid_time` rises
while `poses` stays flat, compare two `[MOTION_CLOCK]` rows. `zero` counts zero
timestamps and `high` counts timestamps with the sign bit set. For consecutive
rejected long reports from the same source, `both_forward` counts pairs in
which both the inner sensor clock and sample counter advanced. `zero_vectors`
counts reports with all four sensor vectors empty. These measurements help
explain a freeze without publishing invalid poses or logging head movement.

## Find nearby

Open **Find** in NTPods while your earbuds are connected. The earbud meter uses
the [nearby finder](CONTROL-EXTENSIONS.md#nearby-snapshot-24-bytes). AirPods Pro 3
on 9B47 can also provide a separate case meter. The dongle checks the component
list against the serial numbers reported by both buds and the case. The match
stays in RAM when you dock the buds. After a dongle reboot, connect them again
to identify the case. No Apple Account or Find My enrollment is involved.

The meter shows Bluetooth signal strength. Position, walls and nearby objects
affect the reading. If the case has stopped advertising, open its lid nearby.
The dongle can only extend an existing broadcast within radio range.

While Find is open, NTPods requests brief connections to the matched case.
The optional background setting runs for 24 hours from the first fresh signal.
After expiry a new observed lid opening starts another window. Keep NTPods
running and the PC awake. Streaming, mic use, handoffs and firmware updates
take priority. Keeping the case discoverable can use additional battery.

Feature 36 uses two request bytes. Send `[36, 0]` for status, `[36, 1]` to start
or renew the five-second lease, and `[36, 2]` to stop. The response follows
the 24-byte nearby layout. In byte 1, bit 7 means the case was identified,
bit 6 means the identified case has a live lease, and the low six bits give
the state. Before identification both flags are clear. A reading expires at
15 seconds. The radio considers only connectable public setup advertisements
at most two seconds old, and waits eight minutes after a successful link.
The `r` diagnostic reports matched broadcasts, attempted links and successful
links separately. A link does not prove the case will keep broadcasting.

## Triple-press shortcuts

Feature 35 is USB-only. It leaves report 2 and the audio interfaces unchanged.
The Pico captures the classified triple press
for both stems while NTPods or the [CLI](CLI.md#triple-press-shortcuts) holds the lease. The client decides what
to do with each side. Other presses, holds and swipes stay native.

Use the current report-3 connection generation. Each request is 14 bytes
`[35, action, control_session:u32, owner:u32, ack:u32]` in little-endian order.

| Action | Arguments and effect |
| --- | --- |
| 0 · Probe | Send all zero arguments. Read model support, eligibility and the current control session. Older firmware returns Unsupported. |
| 1 · Renew | Use that session, a new nonzero owner ID for the lease and an initial acknowledgement of zero. Poll about every 250 ms. Only the matching owner can renew. |
| 2 · Stop | Send the same session and owner with zero acknowledgement when disabling the shortcuts, changing boards or exiting. |
| 3 · Previous Track | Supply the current session, owner and exact pending sequence in `ack`. Queue one USB key and consume that press on success. A stale or missing press cannot issue a key. This action does not extend the lease. |

The 18-byte response contains version 1, flags, event, bud, then three
little-endian u32 values (control session, owner, sequence) and the event age
in milliseconds as a little-endian u16. Flag bits are supported (1), eligible
(2), leased (4) and mask submitted locally (8). Probe, Stop and Previous Track return only
the first two flags and the session. Renew returns event 7 for a triple press
with bud 1 for left or 2 for right. An empty queue has zero event, side,
sequence and age. See the [example frames](../protocol/vectors.json).

Renew with zero acknowledgement to read the same head again. Mark each
sequence handled before starting a toggle. Check that the same event, owner,
session and side are still current before a write. Acknowledge the exact
sequence on the next poll even if the operation failed. Never replay a toggle
after a lost reply. The four-entry queue drops excess presses and expires
events after 1,500 ms. A stale acknowledgement cannot acquire a new lease.

The lease expires after three seconds without renewal. USB loss, a primary
change, a call, microphone use or a handoff can end it sooner. The Pico
withdraws delegation over the available control channel and reestablishes
the native baseline on a fresh eligible connection. The mask has no verified
AirPods acknowledgement. Feature 35 never writes a hearing profile.

## Stem volume

From 0.1.48, native AirPods gain is retained. A fresh, transaction-matched AVRCP
INTERIM after CHANGED becomes the physical volume report. USB's master Feature
Unit publishes that report through its AudioControl interrupt endpoint. Host
UAC SET requests remain absolute AirPods commands; the host's finer dB request
is retained when the AirPods confirm its coarser mapping. A real clamp is still
reported. A pending older registration cannot replace a newer accepted SET.

A stem change no longer generates a USB volume key or a later gain restoration.
There is no artificial near-maximum anchor. Native 0–127 gain and the buds' own
step size remain intact; pausing, resuming and refreshing readback do not move
volume. Unknown gain is never guessed. Unsent work from a previous USB session,
peer or ownership epoch is cancelled. A genuine host SET received while standing
by can be deferred to the next confirmed takeover; an old owner's gain is not
replayed merely because a connection returns.

The dongle does not scale USB PCM by volume. Explicit USB mute zeros samples and
retains the gain for unmute. Windows uses the advertised hardware master control;
player and session volume controls may still alter their own audio.
See [host volume](HOST-VOLUME.md) for gain ownership and software mixers.

The previous HID-relative/anchor scheme, its audible dip/rebound and premature
maximum cues are recorded in [volume evidence](VOLUME-EVIDENCE.md). The captured
Mac gain changes remained at the new level and did not restore an anchor. The
captured AACP manual-volume feedback remains a separate unverified difference;
it is not treated as an enable command or guessed compensation.

Target-role volume requests are counted separately from controller-role
physical-gain notifications. They do not replace physical readback or emit a
second key. The existing HID media collection continues to carry playback and
track controls.

### Serial volume diagnostics

The bare `t` diagnostics command remains available.
Version 0.1.35 adds two manual `[VOLUME]` status lines to `t`: actual host SET
revisions/session, HID receipts, relay state, physical readback,
pending AVRCP commands and valid volume-event counts. These counters do not
change gain or print per packet. From 0.1.36, `sent` counts completed USB volume
press transfers, rather than reports merely queued at the endpoint. Historical
relay fields (`relay`, `waiting`, `anchor`, `restoring`) remain as zero from
0.1.48; their behavior is removed. Native readback and target-role SET counts
remain live.

From 0.1.37, bare lowercase `v` resets and arms a volume-only history for 60
seconds; wait for `[VOLTRACE] armed` before the test gesture. Uppercase `V`
freezes and dumps at most 16 chronological records. Keep DTR asserted throughout:
closing the console cancels recording and dumping. Ordinary `t` does not arm it.
The ring uses 256 bytes for records, never allocates and never prints from a
Bluetooth callback. Main emits one short line at a time after earlier CDC output
drains. A later arm clears the previous history.

Each `[VOLTRACE]` row contains four hexadecimal 32-bit words: wrapping microsecond
time; event/ctype/transaction-label/state/status metadata; incoming, previous,
desired and sent level bytes; and low 16-bit completed/expected HID counters.
The versioned header and `volume_trace.h` define the layout. This captures control
ordering only, not audio, microphone payloads or full Bluetooth traffic.

## Restart Audio

USB HID feature 27 takes a six-byte request. The bytes are the feature ID,
action (`0` query or `1` start), and a nonzero little-endian `u32` request ID.
It returns eight bytes with version `1`, phase, input (`1` USB, `2` reserved
for the legacy relay), zero reserved byte and the echoed request ID. Phases 1–3 wait for
Suspend, Start and fresh audio respectively. Phase 4 confirms the first new
program packet accepted for transmission. Phases 5 and 6 report cancellation
or an unconfirmed restart. Query with the same ID until the attempt settles.
This command requires an owned AAC-ELD stream. The dongle verifies the same
peer, media channel and input at each stage. The receipt measures submission
to the Bluetooth stack. Listening is needed to verify that sound recovered.

If the input changes after the dongle's Suspend succeeds, cancellation
leaves the old request at phase 5. The current owner can start playback
again when there is fresh demand. A pending Start must resolve first and
keeps its original deadline. A pause requested by the AirPods remains in
effect. A host may retry an unconfirmed local stop once within 30 seconds
with a new request ID on the same channel and input.

## Four-hour charge request

Typed USB feature 33 takes 40 bytes. Byte 0 is 33. At offset 1 supply the
current feature 28 control session (u32). Offsets 5 and 9 contain Unix
seconds and sub-second microseconds (u32). Offset 13 contains 25 (u16).
At offset 15 supply the same UTC time as 25 ASCII bytes in the form
`YYYY-MM-DDTHH:MM:SS+00:00`. Integers are little-endian.

Only the selected, encrypted Pro 3 connection on 9B47 with a reported
enabled optimized charging preference is eligible. The Pico supplies
the clock header, fixed prediction clear and four-hour window. The
clock must be nonzero and the window must fit in u32 seconds. The
three sends share the transport and one three-second deadline. A changed
control session, active bud, model or setting report invalidates the
operation. A completed RPC returns one byte, the count of packets sent
(0–3). A lost reply leaves the result unknown. Even 3 says nothing
about acceptance or the actual charge level. Do not retry automatically.
The two policy writes are excluded from generic raw AACP requests.

## AirPods update transport

Report 2 capability `0x0400` advertises typed feature 26 on USB report 3.
It uses the existing 42-byte HID fragments and 512-byte transaction limit.
All multibyte values below are little-endian. Every request starts with
feature 26 and one action byte. The rest of the request and its response are:

| Action | Request fields | Response fields |
| --- | --- | --- |
| 0 Probe | Empty | Version `u8=1`, current AACP session `u32` |
| 1 Open | Version `u8=1`, selected address (6 bytes in report-2 order), report-2 generation `u32` | Version `u8=1`, token `u32`, TX and RX limits `u16` each, FIFO depth `u8` |
| 2 Status | Token `u32` | Version `u8=1`, last submitted TX `u32`, staged TX `u32`, staged bytes `u16`, RX head `u32`, RX head bytes `u16`, RX count `u8` |
| 3 Send | Token `u32`, TX serial `u32`, total `u16`, offset `u16`, up to 498 bytes | Empty |
| 4 Read | Token `u32`, RX serial `u32`, offset `u16` | Up to 512 raw frame bytes |
| 5 Acknowledge | Token `u32`, RX serial `u32` | Empty |
| 6 Close | Token `u32` | Empty |
| 7 Select bulk data | Token `u32` | Empty |
| 8 Read route hints | Token `u32` | Version 1, two downstream route IDs (`u16` each, zero if absent) |

Action 8 is a read-only HID request. Some buds announce a downstream route
only once per connection. The Pico retains up to two IDs between host
transactions on that link. Withdrawal removes an ID. A primary, peer, USB
generation or control session change invalidates both. A host may probe an ID
during discovery, but must read the model and versions again before trusting it.

TX and RX numbering start at 1 for each session. TX fragments must be
contiguous. Status distinguishes staged data from a complete frame accepted
by L2CAP. RX reads return the oldest frame until its serial is acknowledged.
The Bluetooth transport passes complete AACP `0x004f` messages to and from
the selected bonded pair. Archive trust, component discovery, firmware range
requests, case personalization and Apply belong to the host. An open session requires idle audio
and stays scoped to the current USB control generation, encrypted link and
primary bud. The five-second idle lease is renewed by status requests.
Overflow, link changes and expired sessions retire pending data.

For installation, open the Pico's matching CDC serial port, then select bulk
data on HID. After this, Status, Send, Read and Acknowledge use CDC only.
A serial request starts with `APU1` and a `u16` length, followed by the
feature payload up to 512 bytes. A response starts with `APU1`, a `u16`
payload length and a `u8` RPC error (0 on success), followed by the response
payload. Use one transaction at a time. Open, Probe and Close use HID.
Closing the serial port ends the bulk session and restores serial diagnostics.

## Optional primary-earbud diagnostics

Typed USB feature 31 reads a single MTIC offer while audio and microphone
use are idle. It shares the exclusive transport lease with feature 26.
The two tokens cannot be interchanged. The reader sends only direct-root
sync, protocol negotiation, model and active-version reads, an exact MTIC
announcement acknowledgement, bounded ranges and explicit transfer completion.
No CDC, firmware offers, Apply, signing, case forwarding or arbitrary UARP
sends are exposed here. Relay and case assets require another source.

Use the connected peer and USB generation from report 2. Integers below are
little-endian except for the original UARP bodies. Polling drives the
exchange. A lease expires after five seconds idle or 120 seconds total.
Offers arriving before the current Sync reply are ignored. One offer can
wait through negotiation. It is acknowledged only after the direct root
reports a supported protocol, a Pro 3 earbud model and its active version.
Starting audio, changing the selected device, losing the primary or USB
connection, or replacing the AACP session cancels the lease.

| Request bytes | Reply |
| --- | --- |
| `31 1 1` + six peer bytes + u32 generation | Version 1 and a nonzero u32 token |
| `31 2` + token | 55-byte status described below |
| `31 3` + token + u32 offset | Empty while pending, then the offset followed by 1–448 bytes |
| `31 4` + token | Empty on acceptance. Poll for state 2 to confirm completion |
| `31 5` + token | Empty. Release the reader without requesting completion |

Status starts with version 1, state (0 waiting, 1 ready, 2 done), negotiated
UARP version (5 or 6) and a reserved zero. Once ready, offsets 4, 9 and 25
contain a five-byte model (A3063/A3064), four big-endian active-version
words and the original 30-byte announcement. That announcement is `MTIC`,
big-endian u16 type 10, u16 ID, four u32 version words, u32 total bytes and
u16 part count. The limits are 128 KiB and 64 descriptors. Read from offset
zero and advance by the actual response length. Repeating the current offset
returns the retained data. The Pico holds only a header and one chunk.

**Explicit completion may consume the pending diagnostic.** First validate
the collected SuperBinary v2 against the announcement, including the 44-byte
header and contiguous 40-byte descriptor table. Require an MTIC tag, nonempty
metadata and a complete nonempty payload for every descriptor. Reject overlaps
among all sections, including global metadata. Preserve opaque event data.
The CLI closes without completion unless explicitly invoked with `--finish`.
Save or retain the validated data
before sending operation 4. A missing offer or an asset without a particular
record gives no evidence about playback quality.

## Microphone timing

USB typed feature `[32]` requires the current control connection. The
read-only response is a 144-byte snapshot, pinned across all pages of that
RPC. The exact offsets are in the `mic_timing` layout of
[dongle-protocol.json](../protocol/dongle-protocol.json). The first four
bytes are version 1, running (0 or 1), capture owner (0 none, 1 USB, 2 legacy call)
and zero. Remaining fields are little-endian unsigned 32-bit words. No
payload samples or identifiers are stored by this feature.

A successful mic START send begins a new nonzero `mic_session` on this boot.
A close or watchdog teardown freezes that session, and control retirement
clears it. A zero mic session means no recorded stream. Count differences
are comparable only within one boot, control session and mic session. Host
elapsed time, counters and positive clock steps use modulo 2³² arithmetic.
The read samples decoder and USB progress independently while the stream
runs. Work in flight can finish after close.

Only structurally complete AACP `0x58` subtype 1 packets on the running
channel participate. Every unit must fit in the packet and carry at least
two AAC-ELD bytes. Subtype 0 control messages leave the comparison intact.
A malformed audio packet or change in primary selector breaks
the comparison chain. A coordinated swap followed by its role report
counts as one change. `packet_pairs` counts compared packet boundaries.
`irregular_batches` counts packets with a unit count other than four. This
is a reference for the traced writer, not a requirement for decoding.

- `arrival_*` measures host BTstack handling intervals. `header_*` is
  the sender's 32-bit millisecond clock at byte 18. Differences compare
  intervals on their own clocks. A repeated header has zero interval.
  Backward deltas (high bit set) are counted separately and excluded from
  forward maxima and the maximum absolute difference. The last deltas
  are raw unsigned steps, zero when there is no previous packet.
- The 32-bit positions before each length byte start at offset 22.
  `within_uneven` and `across_uneven` count steps other than 180 ticks
  inside a packet and at its boundary respectively. They include repeated
  and backward positions. The two tick maxima include only forward steps.
  The traced 9B47 writer can rebase between packets. An unusual step
  cannot establish loss or justify a decoder reset.
- First-event packet numbers start at 1, with 0 for no such event.
  `first_uneven_slot` starts at 0, so 0 identifies a packet boundary.
  `first_uneven_ticks` is the raw position delta. The associated arrival
  and header steps belong to the incoming packet and are zero if it had
  no predecessor. Rejection elapsed time is measured from mic START.
- `submit_rejected` counts failed queue submissions. `decoded` counts
  valid decoder frames, including those discarded at a full PCM queue.
  `published` counts those delivered into the PCM queue. `usb_zero_frames`
  counts mono frames short at USB reads during that session, including
  initial priming.

## USB bootloader entry

Open the identified board's USB CDC serial port with DTR asserted and send the
exact lowercase line `bootsel` with LF or CRLF. From 0.1.46, capability 256
indicates that this explicit maintenance request may interrupt playback, capture,
calls and pending audio transitions. It does not wait for the host to release
its audio interfaces. Ordinary discovery, status requests and physical button
gestures do not authorize an update.

`[BOOTSEL] ready` means the request was accepted, not that boot ROM is already
running. Firmware allows 20–100 ms for the reply to drain, verifies that the same
DTR session is still connected, then calls the Pico SDK's `reset_usb_boot(0, 0)`
from main context outside the Bluetooth lock. On RP2350 this resets the whole
chip into ROM, stopping USB audio and both cores. No asynchronous audio cleanup
or endpoint-idle wait can prevent the explicitly requested update. Verify that the same board
serial reappears as `2E8A:000F` before using picotool. Firmware installation is a
separate action; entering BOOTSEL does not erase flash or pairing storage.
Versions 0.1.34–0.1.45 reject active audio or transitions with `[BOOTSEL] busy`.
Those versions may need one physical BOOTSEL entry to install 0.1.46. Do not loop
or assume an old board supports interruptible entry without capability 256.
