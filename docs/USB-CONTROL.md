# USB controls, version 1

Version-1 reports include the typed features described in
[control extensions](CONTROL-EXTENSIONS.md).

Audio and the microphone use the Windows USB Audio 2 driver. Media keys use HID.
NTPods uses a separate vendor HID collection on the same interface; opening it
does not connect Bluetooth, start audio, or enable the microphone. CDC remains
a debug console. No custom Windows kernel driver or Test Mode is required for USB.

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

## Head tracking preview

Build with `-DAIRPODS_HEAD_TRACKING=ON` for AirPods Pro 3 motion over USB HID.
On the audio personality (`CAFE:4015`, USB device revision `0x0102`), find the
vendor HID collection with usage page `0xFF31` and usage `0x01`. Match its USB
serial to the dongle selected for playback. Motion is nested under that
collection at usage `0x03`, keeping the legacy HID collection list and stereo
UAC2 formats. Linux sees one hidraw device per dongle. The control-only
personality does not expose motion.

- Feature report `[0x05, 100]` requests a 10 ms interval. Use `[0x05, 50]`
  for 20 ms or `[0x05, 30]` for approximately 33.3 ms. Renew once per second
  and send `[0x05, 0]` to stop. Game Mode caps this stream at 50 Hz with the
  default 15 ms receiver target, until normal buffering is restored. A local
  build with `-DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=OFF` uses a 30 Hz cap.
  An explicit 30 Hz USB request still requests 30 Hz from the buds.
  GET returns the requested rate. Measure the delivered rate from the AirPods'
  sample timestamps. A new USB rate request discards pending motion from the
  old request. The Game Mode cap updates the existing stream in place.
  When an AirPods packet contains several motion samples, USB receives the
  newest valid timestamp for the active bud. The dongle also accepts the
  short type-5 and type-7 reports observed on firmware 9B47.
  After three seconds without a valid report, the dongle restarts only motion.
  If the restarted sensor is silent, the dongle asks the AirPods to advertise
  their services again. If the mapped sensor keeps sending reports with an
  invalid timestamp, it leaves the subscription running so a fresh timestamp
  can reach USB. After three unanswered discovery requests it probes every ten seconds
  while the host keeps its lease. Game Mode's rate cap still applies on recovery.
  USB suspend or detach revokes the request. Once the dongle owns audio and
  discovers the Pro 3 motion service, it can start the sensor while waiting
  for the buds to identify the primary. The first role report preserves the
  service. The next fresh pose carries the confirmed role so the host can use
  the correct calibration. A primary change triggers fresh discovery.
  Microphone use suspends motion. When the phone takes audio ownership, the
  dongle discards its pending pose and stops sending sensor commands. On return
  it discovers the service again. If tracking was active before the handoff,
  it clears the FIFO and reporting interval before requesting fresh samples.
- Read input report ID `0x04`, 51 bytes including the ID. Revision `0x0101`
  used input ID `0x01` and feature ID `0x02` on a separate interface with
  usage `0x03`. Offsets below begin
  immediately after the ID. Integers are little-endian and vectors are in the
  bud's raw axis order.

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
The Windows renderer owns pose calibration, recentering and HRTF processing.
On Windows, NTPods takes the surround mix from Steam Streaming Speakers and
renders it to the dongle’s stereo endpoint.
[Windows setup](https://github.com/Ripthulhu/ntpods/blob/dongle-only/docs/PICO-DONGLE.md#spatial-audio)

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
player/session volume controls may still alter their own audio. Android's normal
USB mixer can apply an additional software gain, so full native synchronization
requires the privileged [host bridge](HOST-VOLUME.md). Standalone native stems
remain usable without that bridge, but the firmware does not claim to disable
Android's mixer or synchronize its software slider by itself.

The previous HID-relative/anchor scheme, its audible dip/rebound and premature
maximum cues are recorded in [volume evidence](VOLUME-EVIDENCE.md). The captured
Mac gain changes remained at the new level and did not restore an anchor. The
captured AACP manual-volume feedback remains a separate unverified difference;
it is not treated as an enable command or guessed compensation.

Target-role volume requests are counted separately from controller-role
physical-gain notifications. They do not replace physical readback or emit a
second key. The existing HID media collection continues to carry playback and
track controls.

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
The existing bare `t` diagnostics command remains available.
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

## Companion collection

Identify the collection by usage page `FF31`, usage `0001`, feature report length
64 and the `APDG` version handshake. The development USB VID/PID is `CAFE:4015`;
it is not sufficient identification by itself. Never open a consumer-keyboard
collection for commands. This version requires exactly one dongle; commands are
disabled when multiple dongles are present.

All offsets include HID report ID 2 at byte 0. Integer fields are little-endian.
Both directions have bytes 1–4 `APDG`, byte 5 version 1 and byte 6 length 64.
Unknown versions, malformed lengths and nonzero reserved command bytes are
rejected. GetFeature reads a cached snapshot; SetFeature queues at most one
command. Bluetooth work runs on core 0, outside the USB interrupt.

## Status report

| Offset | Meaning |
|---|---|
| 7 | Flags: A2DP connected (1), AACP ready (2), streaming (4), phone connected (8), microphone active (16), phone pairing (32), USB playback (64) |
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
| 42–43 | Capabilities: pair/reconnect (1), confirmed noise-control support (2), phone pairing (4), settings transport (8), typed feature RPC (16), settings workflow lease (32), battery observation flags (64), USB host volume authority (128), active-audio runtime update (256), explicit routing handover (512) |
| 44 | With capability 64: component present mask, left 1, right 2, case 4 |
| 45 | With capability 64: components observed through case BLE association, same bit order |
| 46–63 | Reserved zero |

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

## Command report

Byte 7 is opcode: 1 reconnect selected AirPods, 2 start AirPods discovery/pairing,
3 change listening mode, 4 open the 120-second phone pairing window.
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
Sensor streaming, case ringing and companion handoff are not exposed.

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

A completed response is immutable until the next transaction. Read its pages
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
USB and the bonded phone have separate assembly buffers, sequences, receipts and
completed responses. Shared ATT/AACP execution has one owner; a competing commit
returns busy while it runs. One client cannot page or cancel another's response.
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

Cached report requests contain one slot byte: model/firmware (1), Hearing Aid
`09/2C` (2), assistance gate `09/33` (3), PME `53` subtype 2 (4), ear state `06` (5).
For slots 1–5, a present response is its age in milliseconds (`u32`), report revision (`u32`)
and original AACP packet; an empty response means unknown. The revision advances
on every matching report, including an identical or malformed replacement, and
resets with the connection session. Oversized replacements clear the slot;
bounded malformed packets reach the host parser and clear its known state.
Microphone and sensor payloads are never copied into these reports.
Slot 6 returns the versioned settings snapshot defined in
[control extensions](CONTROL-EXTENSIONS.md), rather than a raw packet.
From firmware 0.1.64, slot 7 returns the validated EQ report with the same
age/revision envelope; an absent or malformed EQ stays unknown.
Slot 8 returns the 31-byte AACP Case Information v3 report (`0x0023`) with
the same envelope. Invalid reports leave the last valid report intact for
the current control session. The cache clears when that session ends. To
refresh it on a recognized AirPods Pro 3 pair, use the existing settings
workflow lease and send the six-byte AACP request `04 00 04 00 22 00`, then
read slot 8 until its revision changes. The case version comes from this
report, independently of the earbuds' version in slot 1. Run
`python tools/airpods.py case-firmware` to perform the read.
Ear detection uses fresh slot-5 reports and player ownership in the host app;
the firmware never sends a global resume command for ear reinsertion.

ATT opens Basic-mode PSM `001F` on the selected, encrypted Classic link; it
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
buds are in the case, idle playback/recording, no phone connection, and the known
Pro 3 model/firmware combination. Firmware rechecks fresh in-case reports and
idle audio at the actual send, including retries. This extra guard covers the
single-byte ATT Write Request (`12`, value `31`) used by the self-check command.
Cancellation stops waiting only. Model-specific guards match NTPods; raw
calibration data is not a calibrated hearing test.

USB audio, microphone and stem controls have worked on Pico 2 W without NTPods.
The current candidate's remaining hardware checks are recorded in
[audio continuity](AUDIO-CONTINUITY.md); prior listening results do not validate
every later firmware change.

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

TX and RX numbering start at 1 for each session. TX fragments must be
contiguous. Status distinguishes staged data from a complete frame accepted
by L2CAP. RX reads return the oldest frame until its serial is acknowledged.
The Bluetooth transport passes complete AACP `0x004f` messages to and from
the selected bonded pair. Archive trust, component discovery, firmware range
requests and Apply belong to the host. An open session requires idle audio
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

## Restart Audio

USB HID feature 27 takes a six-byte request. The bytes are the feature ID,
action (`0` query or `1` start), and a nonzero little-endian `u32` request ID.
It returns eight bytes with version `1`, phase, input (`1` USB or `2` Bluetooth
relay), zero reserved byte and the echoed request ID. Phases 1–3 wait for
Suspend, Start and fresh audio respectively. Phase 4 confirms the first new
program packet accepted for transmission. Phases 5 and 6 report cancellation
or an unconfirmed restart. Query with the same ID until the attempt settles.
This command requires an owned AAC-ELD stream. The dongle verifies the same
peer, media channel and input at each stage. The receipt measures submission
to the Bluetooth stack. Listening is needed to verify that sound recovered.
