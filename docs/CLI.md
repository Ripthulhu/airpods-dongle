# AirPods command line

Use a checkout of `main`, or [download the CLI ZIP](https://github.com/Ripthulhu/airpods-dongle/releases/latest/download/airpods-cli.zip)
and open a terminal in its extracted `airpods-cli` directory.

Run from the repository root with Python 3.10 or newer. The CLI uses the existing
USB HID protocol through Windows' built-in HID driver or Linux/Android `hidraw`.
Firmware installation requires `pyserial`. Other commands use the Python standard library. Use the
[current firmware release](https://github.com/Ripthulhu/airpods-dongle/releases/latest)
for the supported control protocol. Linux/Android requires access to the
dongle's hidraw node.

```powershell
python tools/airpods.py help
python tools/airpods.py --help
python tools/airpods.py help set
python tools/airpods.py help mode
python tools/airpods.py status
python tools/airpods.py battery
python tools/airpods.py battery --json
python tools/airpods.py case-firmware
python tools/airpods.py check-update
python tools/airpods.py check-update --verify-download
python tools/airpods.py connect
python tools/airpods.py disconnect
python tools/airpods.py restart-audio
python tools/airpods.py reconnect-policy
python tools/airpods.py reconnect-policy manual
python tools/airpods.py settings
python tools/airpods.py get mode
python tools/airpods.py set mode transparency
python tools/airpods.py set ear-detection on
python tools/airpods.py set microphone auto
python tools/airpods.py set en352-protection on
python tools/airpods.py get loud-sound-reduction
python tools/airpods.py set game-mode on
```

With multiple dongles attached, put `--serial YOUR_PICO_USB_SERIAL` before the
command. The serial identifies the Pico, not the AirPods or a COM port:

```powershell
python tools/airpods.py --serial YOUR_PICO_USB_SERIAL get mode
```

Close NTPods and other HID control clients before using control commands. USB
clients share one transaction channel; a busy result is an error, not permission
to cancel another client's work or retry a write. Serial diagnostics can remain
open during ordinary HID commands. Firmware installation needs the serial port.

## Commands

| Command | Result |
|---|---|
| `help [COMMAND_OR_SETTING]` | Commands, examples and accepted values; never opens hardware |
| `status` | Connection, settings readiness, output codec and cached batteries |
| `battery [--json]` | Current-session AACP percentages, raw charging states, report ages and revisions |
| `firmware` | Version of the firmware running on the Pico dongle |
| `case-firmware` | Fresh charging case firmware build reported by the connected AirPods Pro 3 |
| `check-update [--verify-download]` | Compare the connected AirPods Pro 3 earbud build with Apple's public catalog |
| `update-firmware --install` | Install Apple's latest verified AirPods Pro 3 earbud build over USB |
| `update-firmware --verify-build BUILD` | Read both earbuds' active builds through a fresh updater session |
| `pair [airpods\|phone]` | Start new AirPods pairing (default), or open phone pairing for 120 seconds |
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
owns audio. Leave the USB player or Bluetooth relay playing and close the
microphone. The command waits for the dongle to send a new music packet after
one Suspend/Start on the same connection. If the first reply goes missing,
the CLI checks the original request on that connection. It keeps the Game Mode
choice and volume. If the route changes or the dongle cannot confirm the
restart, the command stops and reports the result.

For `case-firmware`, connect the AirPods Pro 3 and close microphone input. The
command asks the buds once and waits for a new case report. This read works even
when the case and earbuds run different builds. An older dongle reports that it
cannot read the case version. If the buds do not reply, the command reports that
the current case version is unknown.

For `check-update`, connect the AirPods Pro 3 and close microphone input. The
CLI reads the current connection's public earbud build and requests Apple's
model-specific catalog over HTTPS. Every Pro 3 uses the same catalog URL. The
device name, serial numbers, Bluetooth address and installed build stay local.
The case has its own version and the command reports it separately when available.
A missing case report still permits an earbud comparison. The check makes no
claim about the individual left and right versions or case update availability.

Use `--verify-download` to fetch the latest catalog archive into temporary
storage and check its byte length, SHA-256, Pro 3 bundle identity and firmware
build. The CLI deletes the temporary archive when it finishes. Both forms
leave the installed earbud and case firmware untouched.

## Install AirPods Pro 3 earbud firmware from Windows

Use a dongle build that advertises the USB update transport. Pause playback
and end calls on every device using the AirPods. Close the player, microphone
input, serial monitor and competing dongle controls. Keep the case open with
both earbuds nearby and connect the saved pair to the dongle. Specify `--serial`
when more than one Pico is attached. Install `pyserial` for the bulk transfer.

```powershell
python -m pip install pyserial
python tools/airpods.py update-firmware --install
python tools/airpods.py update-firmware --verify-build 9B47
```

The install reads the two earbuds independently, fetches and verifies Apple's
archive, and serves the requested image ranges. A secondary earbud can reboot
while the primary stays connected. The CLI then reads both versions through
the primary. If that connection drops, it waits for the same pair to reconnect.
The AirPods verify and apply the image. An acknowledgement or a
staged build is insufficient. Success requires a fresh active version equal
to the requested build from each earbud. After an interrupted check, read the
target build again with `--verify-build`. The CLI keeps Apply intents in
`%LOCALAPPDATA%/AirPodsDongle/update-attempts` and skips resending them for the
same dongle, pair, component and target build.

The charging case can report its active version, when available. This command
updates the earbuds. Case installation uses a separate Apple personalization
flow. The [USB update contract](USB-CONTROL.md#airpods-update-transport)
describes the dongle side.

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

`conversation-awareness on` enables speech detection and the dongle's smooth
music attenuation/restoration on USB and relay input. It does not change host or
AirPods volume settings. Known dongle call/microphone paths suspend automatic
behavior. Generic USB does not identify a host call using the host's own
microphone; its audio can receive the same processing as music.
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

To pair a phone to the dongle's Bluetooth relay, stop playback and microphone
use, disconnect any existing phone relay connection, then run:

```powershell
python tools/airpods.py pair phone
```

This opens a 120-second phone pairing window. Select **AirPods Dongle** in the
phone's Bluetooth settings. It does not clear the saved AirPods bond or promise
that phone pairing has completed. `--replace` does not apply to phone pairing.

`disconnect` releases the AirPods without erasing pairing. Automatic reconnect
remains held off until an explicit `connect`, a dongle button press or reboot.
It also establishes that hold if the saved AirPods are already disconnected.
Incoming connections from the AirPods do not override the hold.

New firmware confirms `connect` using the matching routing receipt and actual
audio ownership, and waits for `disconnect` to finish closing the connection.
Accepted requests can take several seconds to finish. The CLI stops waiting if
the receipt is replaced, the device disappears or completion times out; it never
resends the request. On older firmware without routing support, `connect` uses
the existing reconnect command and reports only acceptance; `disconnect` is
unsupported, with no pairing or other fallback.

## Reconnect policy

The default `manual` policy avoids grabbing AirPods from another device. The
dongle waits for an explicit Connect/button request or a connection initiated
by the AirPods themselves. Read the policy separately from ordinary status:

```powershell
python tools/airpods.py reconnect-policy
python tools/airpods.py reconnect-policy manual
```

`reconnect-policy auto` is an explicit opt-in to automatic outgoing reconnects.
The multipoint preview reconnects the saved pair's A2DP signaling in standby,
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

### Hearing adjustments

`help SETTING` lists every accepted range. Both `hearing-` and `transparency-`
prefixes offer `amplification`, `balance`, `tone`, `noise-reduction`, `own-voice`
and `conversation-boost`. Tone is `-1`..`1`; noise reduction and own voice are
`0`..`1`; Conversation Boost is `on`/`off`. Hearing amplification is `-1.5`..`1.5`,
Custom Transparency amplification is `-1`..`2`, and balance is `-3`..`3`.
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

A successful USB transmission alone does not confirm a device change. For `set`, the CLI
waits for the requested value with a different report revision in the same
connection generation. A reconnect invalidates the operation. If the cache
already reports the requested value, the CLI prints its age and sends no setting
write; that is distinct from a newly confirmed change.

| Exit code | Meaning |
|---|---|
| `0` | Read/help succeeded, change confirmed, already reported, or pairing/legacy connection request accepted as described in its output |
| `1` | Connection/protocol failure, unknown requested reading, or rejected operation |
| `2` | Invalid command or value |
| `3` | Write may have applied, but confirmation was lost or timed out |

After exit `3`, inspect `get SETTING` and its report age, `status`, or
`reconnect-policy`, depending on the command, before deciding to try again.
Pairing setup can fail after disconnecting or changing a bond, so a failed Pair
receipt is not permission to repeat it blindly. The CLI never retries a write
or reopens another dongle after an uncertain result. Only an explicit `connect`
requests audio ownership; ordinary reads and settings commands do not connect
or change playback volume. Firmware blocks setting writes during microphone use.
