# AirPods command line

Use Python 3.10 or later on Windows or Linux. Download
[`airpods-cli.zip`](https://github.com/Ripthulhu/airpods-dongle/releases/latest/download/airpods-cli.zip)
from the [same release](https://github.com/Ripthulhu/airpods-dongle/releases/latest)
as your Pico firmware and extract it. Run the examples from the `airpods-cli`
directory or the root of a matching source checkout.

## Check the connection

Windows uses the built-in HID driver. On Linux, allow access to the board's
`hidraw` device. Basic controls use the Python standard library. Installing
AirPods firmware also requires `pyserial` and access to the matching serial port.

```sh
python tools/airpods.py help
python tools/airpods.py firmware
python tools/airpods.py status
python tools/airpods.py battery
python tools/airpods.py settings
```

`firmware` identifies the Pico build. To check for **AirPods** updates,
use [`check-update`](#check-the-current-firmware). To connect a pair,
follow [pairing and connections](#pairing-and-connections). You can save the
[reconnect policy](#reconnect-policy) and [Game Mode buffer](#game-mode-receiver-buffer)
while the dongle is idle.

For one setting, check the accepted values and current reading before
changing it. For example, on a model with Transparency mode, run

```sh
python tools/airpods.py help mode
python tools/airpods.py get mode
python tools/airpods.py set mode transparency
```

With multiple dongles attached, put `--serial YOUR_PICO_USB_SERIAL` before the
command. The serial identifies the Pico, not the AirPods or a COM port:

```powershell
python tools/airpods.py --serial YOUR_PICO_USB_SERIAL get mode
```

For [saved triple-press assignments](#triple-press-shortcuts) or a
[motion snapshot](#check-head-tracking) during tracking, leave
NTPods running. Close other HID control apps before direct USB changes. USB
clients share one transaction channel. If busy, wait for the other action to
finish. Never cancel another client's work or repeat an uncertain write.
Serial diagnostics can remain open during ordinary HID commands.
Firmware installation needs the serial port.

## Commands

| Command | Result |
|---|---|
| `help [COMMAND_OR_SETTING]` | Commands, examples and accepted values; never opens hardware |
| `status` | Connection, settings readiness, output codec and cached batteries |
| [`stems`](#triple-press-shortcuts) | Read or save left and right triple presses in NTPods. Use `--run` for direct USB control without NTPods. |
| `battery [--json]` | Current-session AACP percentages, raw charging states, report ages and revisions |
| `charge-to-full` | Request four hours of full charging on AirPods Pro 3 running 9B47 |
| `hearing-backup FILE.bin [--compare]` | Save or compare an enrolled Pro 3 hearing profile (9B47) without changing the buds |
| `saved-diagnostics` | Read stored per-ear results on Pro 2, Pro 3 (9B47) or AirPods 4 ANC |
| `receiver-report` | Inspect an offered primary-earbud report in memory without saving or completing it |
| `mic-timing` | Read timing for the current or last high-quality mic session without opening the microphone |
| `motion-status` | Read motion, role and sensor configuration counters without starting tracking |
| `collect-mtic FILE.bin [--finish]` | Save an offered primary-earbud diagnostic asset while audio is idle. Completion is optional. |
| `firmware` | Version of the firmware running on the Pico dongle |
| `case-firmware` | Fresh charging case firmware build reported by the connected AirPods Pro 3 |
| `check-update [--verify-download]` | Compare the connected earbuds with the matching Apple catalog |
| `update-firmware --install` | Install Apple's latest verified earbud build over USB |
| `update-firmware --verify-build BUILD` | Read both earbuds' active builds through a fresh updater session |
| `update-firmware --case-only --install` | Install the matching case firmware separately |
| `update-firmware --case-only --verify-build BUILD` | Check the case's active build without offering firmware |
| `pair [airpods]` | Start pairing new AirPods |
| `connect` | Explicitly connect to the saved AirPods and request audio ownership |
| `disconnect` | Release the AirPods and hold automatic reconnect off, keeping pairing |
| `restart-audio` | Restart the owned AAC-ELD output once and wait for a fresh audio packet |
| `reconnect-policy [manual\|auto]` | Read the reconnect policy, or save a new policy while audio and connection transitions are idle |
| `settings` | Cached scalar settings, with report age or an explicit unknown value |
| `get SETTING` | One scalar report, or a guarded live hearing/EQ read |
| `set SETTING VALUE` | Validate, send once and wait for a fresh matching device report |

`battery` reads the three components' latest AACP reports. It distinguishes
active charging from **Optimized Charge Limit** (status 5) and **Optimized
Battery Charging** (status 6). An omitted component keeps its original age;
an unreported component stays unknown. Unknown status values, including zero,
are preserved without assuming a full battery. `--json` includes the raw
percentage, raw status, receipt revision and AACP control session.

This read requires an accepted AirPods control connection and firmware with
feature 28. Older firmware returns unsupported. It does not subscribe to a new
stream, change charging preferences, or merge nearby BLE observations into the
AACP snapshot. The existing `status` command still works with older firmware
and reports the dongle's ordinary cached battery view.

Use `restart-audio` if AAC-ELD playback keeps glitching while the dongle still
owns audio. Leave the USB player running and close the
microphone. The command waits for the dongle to send a new music packet after
one Suspend/Start on the same connection. If the first reply goes missing,
the CLI checks the original request on that connection. It keeps the Game Mode
choice and volume. If the route changes or the dongle cannot confirm the
restart, the command stops and reports the result.

### Request full charging

On AirPods Pro 3 running 9B47, check the computer clock and run
`python tools/airpods.py get optimized-charging`. If it reports `on`, run
`python tools/airpods.py charge-to-full` to request a four-hour exception.
The dongle sends the UTC clock, clears the current prediction and requests
the timed window. It leaves the permanent preference alone. A partial send
returns exit code 3. No steps are automatically retried. Check `battery`
for later readings. The AirPods do not confirm a final percentage or the
time at which normal charging resumes.

### Check the current firmware

For `case-firmware`, connect the AirPods Pro 3 and close microphone input. The
command asks the buds once and waits for a new case report. This read works even
when the case and earbuds run different builds. An older dongle reports that it
cannot read the case version. If the buds do not reply, the command reports that
the current case version is unknown.

For `check-update`, connect a supported pair and close microphone input. The
CLI reads the current connection's public earbud build and requests Apple's
model-specific catalog over HTTPS. The
device name, serial numbers, Bluetooth address and installed build stay local.
On Pro 3 the command also shows the separate case version when available.
A missing case report still permits an earbud comparison. The check makes no
claim about the individual left and right versions or case update availability.

Use `--verify-download` to fetch the latest catalog archive into temporary
storage and check its byte length, SHA-256, model-specific bundle identity and firmware
build. The CLI deletes the temporary archive when it finishes. Both forms
leave the installed earbud and case firmware untouched.

## High-quality microphone timing

Use `python tools/airpods.py mic-timing` once during capture and again after
closing it. The command prints a JSON snapshot. It never opens the mic,
records audio, resets counters or changes the playback policy. A connected
AirPods control channel and firmware with typed feature 32 are required.

Compare readings only while `control_session` and `mic_session` match. A zero
mic session means no capture since the control connection was established.
The latest result freezes at mic close and is replaced on the next successful
mic start. A disconnect clears it.

- Compare `arrival_max_ms` and `header_max_ms` with
  `max_spacing_difference_ms`. The latter compares the *same* packet pair.
- Compare `within_uneven` with `across_uneven`. The reviewed Pro 3 9B47
  code uses 180 ticks per unit. A clock adjustment between packets can change
  a step even when all units are present.
- Compare `submit_rejected`, `decoded`, `published` and `usb_zero_frames`.
  Startup can require zeros while the first microphone units arrive.
  Check whether this count keeps increasing after warm-up.

See [the wire format](USB-CONTROL.md#microphone-timing) for counter scope
and sentinels. These counters alone cannot prove radio loss or a change in
audio quality.

## Hearing profile backup

On AirPods Pro 3 with firmware 9B47, connect both earbuds and close the
microphone. Use a new file in a private folder. The first command checks
the active pair and reads the fitting and transparency records twice.
The second compares the original with a fresh reading, including after
the primary earbud changes. Both this command and `saved-diagnostics`
work with head tracking compiled out. If the primary changes during a
read, wait for the new role and repeat the command.

```powershell
python tools/airpods.py hearing-backup original.bin
python tools/airpods.py hearing-backup original.bin --compare
```

This is a **plain, unencrypted** LibrePods format 1 file. It includes the
sixteen thresholds, adjustments, mode and media settings, reported gain
swipe and support fields, a hash identifying the pair and a checksum.
Keep it private. Both backup and `collect-mtic` write a temporary file,
flush it and read it back before publishing it under the requested name.
A failed write leaves that name available for a retry.
The CLI never overwrites an existing file or writes
the profile back to the AirPods. Comparison returns 0 for a match, 3 for
changed settings and 1 for an invalid file, different pair or failed read.

## Motion and receiver diagnostics

### Check head tracking

Run `python tools/airpods.py motion-status` twice while tracking is active.
The command reads [feature 30](USB-CONTROL.md#motion-status) without starting
or renewing tracking. Compare snapshots from the same control session.

| What you see | What it means |
| --- | --- |
| `service`, `stage` and `applied_hz` are zero | No active sensor. This is expected after a stop or while waiting for discovery. Check the mic is idle and the PC owns playback. |
| `accepted` and `withheld_no_role` rise together | Samples arrive while the Pico waits for the buds to identify the primary. |
| `published` rises | The Pico queued poses for USB. Count received poses at the host to check delivery. |
| `generation` changes | Start a new comparison. The previous pose may belong to a different source. |

`applied_hz` is the current request. The raw `advertised` byte has unverified
units and reads null when unavailable. Neither value measures delivery.

### Read stored results

Use `saved-diagnostics` to read the last stored per-ear results with both
buds connected. A missing result stays unknown. The command shows component
flags on Pro 2 or on Pro 3 running 9B47, or raw ANC scores on AirPods 4 ANC.
It does not start a self-check, play sounds or edit the hearing profile.

With playback and the mic stopped, `receiver-report` checks for a pending
diagnostic asset without writing a file or acknowledging completion. On
9B47, recognized Pro 3 records include receiver events and earbud battery
history. Unknown layouts are counted separately. No offer or no matching
event tells you nothing about whether playback was clean.

For the 451-byte Pro 3 audio record on 9B47, compare the start, end and
change count for volume mode, volume level and hardware level separately.
These are raw earbud fields. A change does not establish that the Windows
slider moved. The report also separates A2DP and eSCO G/B counters and
breaks down primary-bud swap requests by signal quality, channel hopping,
retransmissions and cooldown expiry. The seven cooldown bins count blocked
requests. The signed improvement fields preserve negative values.
These session totals cannot timestamp an interruption or establish a
packet loss rate. The legacy `silent_packets` and `loud_packets` fields
count audio blocks that meet the low and high signal thresholds. Firmware
can round down or reset either counter.

### Save a receiver report

Pause audio and microphone use on both hosts before running
`python tools/airpods.py collect-mtic receiver.bin`. It waits up to 15 seconds
for an offer from the primary Pro 3 earbud. Every descriptor must be tagged
`MTIC` with complete, nonempty metadata and payload. The CLI checks all
sections for overlap, saves the asset to a new file, flushes it to disk and
closes the session without sending transfer completion. The JSON result shows
`"completion": "not_requested"`. Treat the data as private and keep the printed
source and version information with the file.

**Adding `--finish` may consume the pending report.** This sends transfer
completion only after the file is validated and saved. Structural validation
allows opaque records, including unrecognized events and firmware versions.
The CLI reports `"completion": "confirmed"` only after a matching reply.
The command never installs firmware. The dongle abandons the request when
audio starts, the primary changes or the host disappears. No offer means
the measurement is unavailable. It says nothing about audio quality.

## Install AirPods firmware over USB

### Update support

Match both the earbud and case model numbers.

| Model | Earbuds | Case |
| --- | --- | --- |
| AirPods Pro 3 | A3063, A3064 | A3122 |
| AirPods Pro 2 Lightning | A2698, A2699 | A2700 |
| AirPods Pro 2 USB-C | A3047, A3048 | A2968 |
| AirPods 4 | A3050, A3053 | A3058 |
| AirPods 4 ANC | A3055, A3056 | A3059 |
| AirPods 5 | A3531, A3532 | A3530 |
| AirPods 5 Wireless Charging Case | A3439, A3440 | A3529 |

Case installation and support beyond Pro 3 are experimental. Offline package checks
cover all seven variants. A successful package check alone cannot establish
that a particular pair will accept and activate a build.

### Prepare for either update

Use a matching CLI and Pico build with the USB update transport. Pause playback
and end calls on every device using the AirPods. Close the player, microphone
input, serial monitor and competing dongle controls. Keep the case open with
both earbuds nearby and connect the saved pair to the dongle. Specify `--serial`
when more than one Pico is attached. Install `pyserial` for the bulk transfer.

```powershell
python -m pip install pyserial
python tools/airpods.py check-update --verify-download
```

Check the catalog build. Follow **one** of the sections below. For a case
update, skip directly to [Update only the charging case](#update-only-the-charging-case).

### Update both earbuds

Run the following command only when you intend to update both earbuds.

```powershell
python tools/airpods.py update-firmware --install
```

The CLI checks both earbuds for conflicting staged builds before sending an
image. It repeats that check after downloading and verifying Apple's archive.
If a different build is staged on either earbud, resolve it before retrying.
If both already run the requested build, no Apply command is needed.

On repeated checks the CLI can use the current connection's route IDs to
ask for fresh versions. On older dongle firmware, reconnect the AirPods and
retry if a second check cannot find both earbuds.

The Pico serves each earbud's requested image ranges. A secondary earbud can reboot
while the primary stays connected. The CLI then reads both versions through
the primary. If that connection drops, it waits for the same pair to reconnect.
The AirPods verify and apply the image. An acknowledgement or a
staged build is insufficient. Success requires a fresh active version equal
to the requested build from each earbud. After an interrupted check, read the
target build again with `--verify-build`. The CLI keeps Apply intents in
`%LOCALAPPDATA%/AirPodsDongle/update-attempts` and skips resending them for the
same dongle, pair, component and target build.

If verification is pending, substitute the actual target build for `9B47`
and check again without offering a new image.

```powershell
python tools/airpods.py update-firmware --verify-build 9B47
```

### Update only the charging case

Keep the case powered with both buds inside. Start with the lid open.
Use the separate case command only if you intend to update the case.
On Pro 2 and Pro 3, Apple may receive the case's signing identifiers,
nonce hash and image measurements for personalization. The CLI checks
the returned ticket against the case and firmware. The case checks
the signature. A Pro 3 case update may also consume a pending case
diagnostic asset. `collect-mtic` only saves reports from the primary bud.

The CLI checks reachability before downloading a signed case update. Only
the connection to `gs.apple.com` uses the bundled, fingerprint-checked
[Apple Root CA](https://support.apple.com/en-us/121672). This leaves the
system trust store unchanged. Temporary network failures allow up to three
attempts. A refused ticket or certificate error stops the operation.

If the case announces itself again after an offer and before asking for
data, the CLI waits five seconds for progress. It checks the case model,
route and active and staged builds before making another offer. Up to two
such checks are allowed. A new announcement alone never resends Apply.

```powershell
python tools/airpods.py update-firmware --case-only --install
```

Close the lid when prompted. After Apply, keep the case closed and powered
for about 15 minutes. Reopen it and reconnect both buds. The CLI waits up
to 20 minutes for a fresh connection to the same pair. If verification is
pending, substitute the expected build for `9B47` and run the check below.

```powershell
python tools/airpods.py update-firmware --case-only --verify-build 9B47
```

The case must report that build as active. A staged version or
matching earbuds alone cannot confirm the case update.
[USB update contract](USB-CONTROL.md#airpods-update-transport)

## Triple-press shortcuts

On Pro 2 and Pro 3 each stem can use `previous`, `hearing-aid` or
`conversation-awareness`. Both sides can have the same action. Hearing Aid
requires an existing fitting. Enabling it selects Transparency and keeps
your saved fitting. These assignments leave other gestures and handoff settings alone.

### Save in NTPods on Windows

Use the matching NTPods **dongle-only** preview with the correct pair selected. With no
options, `stems` prints the saved choices. Changing one side preserves the
other. These commands use the running NTPods app and its per-pair settings.

```sh
python tools/airpods.py stems
python tools/airpods.py stems --left hearing-aid --right conversation-awareness
python tools/airpods.py stems --left previous
python tools/airpods.py stems --left previous --right previous
```

Previous Track on both sides restores the native controls. With one side on
Previous Track, the dongle sends a USB media key for that side. The other
side runs its assigned action. A saved preference confirms the assignment.
The AirPods still need to report the required settings for it to work.

### Run directly on Linux or Windows

Close NTPods first. Start with the PC controlling playback and the mic
idle. Choose at least one shortcut. An omitted side uses Previous Track.

```sh
python tools/airpods.py stems --run --left hearing-aid --right conversation-awareness
```

Leave this command running. It suspends shortcuts during a phone takeover
and resumes on a confirmed PC return in the same session. Press Ctrl+C to
stop. If the connection is replaced, start the command again. This mode
leaves saved NTPods preferences unchanged. If the process exits unexpectedly,
the dongle requests native controls after three seconds.

If the current setting is unknown, the listener skips that press. The
other stem can still use its own shortcut. If Hearing Aid changes without
a reply, the listener waits for new reports before accepting another
Hearing Aid toggle. It does not repeat the write.
If the warning persists, reconnect the AirPods and restart the listener.

## Settings readback

Scalar `get` and `settings` read the device-reported cache; they do not force a new Apple
notification or guess a value. Unknown can mean unreported or unsupported. A
device report's age is shown in milliseconds. Model/firmware checks in the dongle
remain authoritative; listing a command does not mean every model supports it.
The CLI opts into the extended catalog for `settings` and the new EN 352/Gain
Swipe commands. Older apps keep receiving their original catalog; older firmware
can still answer the CLI's existing commands through its legacy read form.
Firmware 0.1.65 also handles USB ear-removal Pause and reinsertion Play itself
using standard Consumer media controls, without a companion app or extra driver
on Windows/Linux. It resumes only after its own Pause was delivered and the
stream became idle; connecting the AirPods cannot start playback. The host/player
must support dedicated Play/Pause commands, and generic USB cannot identify every
manual media action, so resumption is best effort.

`conversation-awareness on` enables speech detection. The dongle lowers USB
music during speech and restores it afterward without moving the host or AirPods
volume settings. Opening the dongle microphone suspends this behavior. If a
call uses the host's own microphone, USB audio can receive the same processing
as music.
See the [0.1.66 release notes](releases/0.1.66.md) for validation limits and
the fix for initial wear reports arriving before connection setup finishes.

## Pairing and connections

For AirPods that are already saved on the dongle, use `connect`, or press the
dongle button once briefly. This is an explicit request to reclaim audio and can
interrupt another host. It does not replace the AirPods bond.

For new AirPods, pause playback and microphone use first. Leave both buds in the
open case and put the case in pairing mode (flashing white), then run:

```powershell
python tools/airpods.py pair
```

If AirPods are already saved, the CLI refuses to erase them unless you explicitly
use `pair airpods --replace`. That command disconnects the selected AirPods,
clears their saved bond and starts discovery. Use it only to replace or redo
pairing. A successful response says pairing **started**, not that the AirPods
have already paired. Use `status` to check the eventual connection.

For phone handoff, pair
the phone directly to the AirPods. Standard and diagnostic builds do not
support `pair phone`. Existing phone bonds stay stored but inactive.

`disconnect` releases the AirPods without erasing pairing. Automatic reconnect
remains held off until an explicit `connect`, a dongle button press or reboot.
It also establishes that hold if the saved AirPods are already disconnected.
Incoming connections from the AirPods do not override the hold.

New firmware confirms `connect` using the matching routing receipt and actual
audio ownership, and waits for `disconnect` to finish closing the connection.
Accepted requests can take several seconds to finish. If USB switches between
audio and control-only mode, the CLI can reopen the same Pico by serial number
to read the original receipt. It never resends the command. A missing serial,
replaced receipt or timeout leaves the result unconfirmed.
On older firmware without routing support, `connect` uses
the existing reconnect command and reports only acceptance; `disconnect` is
unsupported, with no pairing or other fallback.

If `connect` reports standby, the Bluetooth link is up but the AirPods
have not confirmed PC audio ownership. Pause the other source and start
PC audio. If it stays silent, press the dongle button once to take over.

## Reconnect policy

The default `manual` policy avoids grabbing AirPods from another device. The
dongle waits for an explicit Connect/button request or a connection initiated
by the AirPods themselves. Read the policy separately from ordinary status:

```powershell
python tools/airpods.py reconnect-policy
python tools/airpods.py reconnect-policy manual
```

`reconnect-policy auto` is an explicit opt-in to automatic outgoing reconnects.
Automatic mode reconnects the saved pair's A2DP signaling in standby,
so the host can enumerate USB audio. It then opens the AirPods control channel.
The first PC media Start requires positive ownership and real audio. When the phone
finishes, ongoing or newly started PC audio can take over. Earlier firmware
can reclaim AirPods during another host's playback. The change takes effect on
subsequent eligible attempts, which may happen immediately. A previous
`disconnect` hold still overrides Auto until Connect, a button press or reboot.
The policy is retained across restarts; the temporary disconnect hold is not.

Pause playback and microphone use and wait for connection changes to finish
before changing the policy. Current NTPods and CLI builds coordinate commands on
the same dongle. Close older control clients that write without the shared lock.
Firmware refuses changes when flash storage cannot safely be updated. A successful save verifies
the stored value before acknowledging it. An unchanged policy sends no write;
the initial default Manual value does not require a saved record.

Policy commands require new firmware. Unsupported firmware or an unreadable
saved configuration returns an explicit error without changing the policy.
An unreadable configuration fails closed to Manual; inspect the firmware/storage
state or restart before deciding whether to try again. Ordinary `status` does
not query policy or use the shared transaction channel.

## Game Mode receiver buffer

```sh
python tools/airpods.py get game-buffer
python tools/airpods.py set game-buffer 60
```

Choose `15`, `30` or `60` milliseconds. The default is **60 ms**. A larger target gives the AirPods
more room to absorb uneven packet delivery. This is the saved receiver
target, separate from the Game Mode switch and measured playback latency.

Pause playback and microphone use before saving. Wait for any connection or
mode change to finish. If the dongle is still busy, close the player or stop
the spatial renderer. Windows can keep sending silence after you press Pause.
You can also run `python tools/airpods.py disconnect`, save the target and
run `python tools/airpods.py connect`. Pairing stays intact.

The CLI checks for USB feature 29 first. Older firmware receives no write.
The dongle keeps the setting across restarts. The CLI skips unchanged values
and reads the saved value back after a write. If confirmation fails, run
`get game-buffer` before retrying.

## Setting values

| Setting | Values |
|---|---|
| `mode` | `off`, `anc`, `transparency`, `adaptive` |
| `microphone` | `auto`, `left`, `right` |
| `ear-detection`, `one-bud-anc`, `conversation-awareness`, `personalized-volume` | `on`, `off` |
| `allow-off`, `pause-when-asleep`, `case-sounds`, `optimized-charging`, `volume-swipe` | `on`, `off` |
| `en352-protection` | `on`, `off`; known AirPods Pro 3, firmware 0.1.64+ |
| `gain-swipe` | `on`, `off`; known AirPods Pro 2/3, firmware 0.1.64+ |
| `smart-routing`, `allow-auto-connect` | `on`, `off`; AirPods settings, separate from the dongle's reconnect policy |
| `loud-sound-reduction` | `on`, `off`; dynamically discovered ATT setting on known Pro 2/3 |
| `game-mode` | `on`, `off`; waits for controller/device confirmation, or explicitly reports waiting for playback |
| `game-buffer` | `15`, `30`, `60` in milliseconds. [Save while idle](#game-mode-receiver-buffer). |
| `eq`, `eq-low`, `eq-mid`, `eq-high` | `on`/`off` for `eq`; integer `0`..`100` for each band; firmware 0.1.64+ and a valid current device EQ report |
| `hearing-aid`, `media-assist` | `on`, `off`; enrolled, writable saved fitting required for On |
| `headphone-accommodations` | `on`, `off`; sets Phone and Media together, preserving tuning curves |
| `accommodations-phone`, `accommodations-media` | `on`, `off`; changes only the chosen processing target |
| `accommodations-preset` | `balanced-slight`, `balanced-moderate`, `balanced-strong`, `vocal-slight`, `vocal-moderate`, `vocal-strong`, `brightness-slight`, `brightness-moderate`, `brightness-strong`, `audiogram` |
| `custom-transparency` | `on`, `off`; preserves the full received tuning record |
| `press-speed`, `hold-duration` | `default`, `slower`, `slowest` |
| `swipe-duration` | `default`, `longer`, `longest` |
| `call-controls` | `default`, `swapped` |
| `crown-direction` | `default`, `reversed` (supported headphones only) |
| `tone-volume`, `case-volume`, `adaptive-strength` | integer `0` through `100` |
| `hold-modes` | comma-separated selection of at least two distinct listening modes |
| `hold-actions` | two comma-separated actions, left then right: `noise-control` or `siri` |

```powershell
python tools/airpods.py set hold-modes anc,transparency,adaptive
python tools/airpods.py set hold-actions noise-control,siri
python tools/airpods.py set tone-volume 75
```

The hold-mode selection is shared by both ears, not an ordered cycle. The CLI
does not silently enable `allow-off` to satisfy another command. `hold-actions`
explicitly sets both sides together. On the wire the right ear is the low byte and
the left ear the next byte, with 1 = Siri and 5 = noise control (Apple's layout as
documented in LibrePods); firmware and CLI up to 0.1.66 had both reversed, which gave the
opposite action whenever both ears were set the same. Tone/case volume refers to notification
sounds, not music volume. No raw ATT packets or hearing-threshold edits are exposed.

### Hearing Aid gain swipes

`gain-swipe` controls stem swipes for Hearing Aid gain. To enable or disable
them, use `python tools/airpods.py set gain-swipe on` or replace `on` with
`off`. The dongle must have received a valid On or Off value first.

Use Transparency with Hearing Aid on and both players paused. During
media playback a swipe adjusts media volume. If Windows keeps USB audio
open, the current firmware waits for at least three seconds of digital
silence before suspending Bluetooth playback. A live microphone or a
background sound can keep playback active.

The AirPods sometimes apply this setting without reporting a change. Each
explicit command sends the value once, even if the cached value already
matches. This lets you reverse a previous request while the cache is stale.
The CLI checks once after sending. A fresh match confirms the change. If
there is no new report, the CLI prints `sent, no fresh AirPods report` and
exits successfully. A fresh conflicting report or a lost connection after
the send gives exit code 3. `get gain-swipe` shows the last device report
and its age.

### Hearing adjustments

`help SETTING` lists every accepted range. Both `hearing-` and `transparency-`
prefixes offer `amplification`, `balance`, `tone`, `noise-reduction`, `own-voice`
and `conversation-boost`. Tone is `-1`..`1`; noise reduction and own voice are
`0`..`1`; Conversation Boost is `on`/`off`. Hearing amplification is `-1.5`..`1.5`,
Custom Transparency amplification is `-1`..`2`, and balance is `-3`..`3`.
For Custom Transparency, amplification plus the absolute balance must
be at most 2. At amplification 1.5, balance can range from −0.5 to +0.5.
A combination that would put either hearing channel outside its valid range is
rejected before writing. Own Voice requires its field in the received record.
These are the captured protocol units, not decibels or playback volume.

```powershell
python tools/airpods.py help hearing-amplification
python tools/airpods.py get hearing-aid
python tools/airpods.py set custom-transparency off
python tools/airpods.py set accommodations-preset audiogram
python tools/airpods.py set headphone-accommodations on
python tools/airpods.py set eq-mid 55
```

Hearing, accommodations and Custom Transparency edits require a current known
Pro 2/3 model and complete received mode records. Their existing mutual-exclusion
rules remain in force. Enable commands never manufacture enrollment or a fitting.
Audiogram uses only a validated writable profile already saved on the AirPods;
stock presets use the same nine anonymous captured blocks as LibrePods.
Preset selection updates the coupled Custom Transparency curves while preserving
its amplification and other adjustments. Fitting edits preserve the remaining
100-byte payload, including the hearing thresholds; no threshold editor or raw
packet command is exposed.

Each complex action holds the existing settings-workflow lease from baseline to
readback. Characteristics are discovered by UUID afresh, with their advertised
write form, and discarded afterward. No ATT handle, mode baseline or lease is
reused after a target/session change. A delayed readback can be read again within
the bounded action; a setting write is never repeated. A partial or uncertain
change exits with code 3 and does not silently restore or overwrite another host's
newer settings. Reading settings never connects, starts audio or runs a hearing test.

## Confirmation and exit codes

A successful USB transmission alone does not confirm a device change. For
ordinary `set` commands other than [gain swipes](#hearing-aid-gain-swipes), the CLI
waits for the requested value with a different report revision in the same
connection generation. A reconnect invalidates the operation. If the cache
already reports the requested value, the CLI prints its age and sends no setting
write; that is distinct from a newly confirmed change.

| Exit code | Meaning |
|---|---|
| `0` | Read/help succeeded, change confirmed, already reported, gain swipe sent, or pairing/legacy connection request accepted as described in its output |
| `1` | Connection/protocol failure, unknown requested reading, or rejected operation |
| `2` | Invalid command or value |
| `3` | Unconfirmed or partial write, unverified firmware version, or hearing backup comparison found differences |

After exit `3`, inspect `get SETTING` and its report age, `status`, or
`reconnect-policy`, depending on the command, before deciding to try again.
Pairing setup can fail after disconnecting or changing a bond, so a failed Pair
receipt is not permission to repeat it blindly. The CLI never retries a write
or reopens another dongle after an uncertain result. Only an explicit `connect`
requests audio ownership. Ordinary reads and settings commands do not connect
or change playback volume. Firmware blocks setting writes during microphone use.
