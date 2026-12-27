# AirPods Dongle control protocol

Use this reference to build a client for a Pico 2 W. Start with
[CLI examples](../docs/CLI.md) for user-facing behavior. Use
[`dongle-protocol.json`](dongle-protocol.json) for the version 1 wire
constants and [`vectors.json`](vectors.json) for byte-level test cases.
The firmware and host tools generate their shared definitions from this
specification.

## First connection

1. Find the [vendor collection](../docs/USB-CONTROL.md#companion-collection)
   by usage and USB serial. The dongle changes USB identity when audio
   becomes available. Reopen the same board after re-enumeration.
2. Read [status report 2](../docs/USB-CONTROL.md#status-report).
   Check the header, capabilities, selected address and connection generation.
   A USB device can be available before Bluetooth audio connects.
3. For a [basic command](../docs/USB-CONTROL.md#command-report), use the fresh
   target and a new sequence. Read the matching receipt. A local receipt
   alone cannot confirm that a setting changed on the AirPods.
4. Use [report 3](../docs/USB-CONTROL.md#settings-transport) for typed features.
   Serialize access and consume the last response page before releasing
   the transaction. Discard stale state when the connection changes.
   Read back uncertain writes before deciding whether to repeat them.

## Find a feature

| Task | Report or typed feature | Contract |
| --- | --- | --- |
| Controls and settings | Report 2, features 1, 2 and 10 | [Settings](../docs/CONTROL-EXTENSIONS.md#settings-rpc-additions) and [workflow lease](../docs/CONTROL-EXTENSIONS.md#settings-workflow-lease) |
| Hearing settings and saved checks | Report 3, cached slots 1–5 and 9, features 10 and 34 | [Hearing transactions](../docs/SETTINGS-PARITY.md#hearing-transaction-details) and [cached reports](../docs/USB-CONTROL.md#cached-reports) |
| Route ownership and reconnects | Features 20, 21 and 23 | [Explicit handover](../docs/CONTROL-EXTENSIONS.md#explicit-routing-handover) and [reconnect policy](../docs/CONTROL-EXTENSIONS.md#reconnect-preference) |
| Audio profile and Game Mode | Features 3, 4, 9 and 29 | [Output profiles](../docs/CONTROL-EXTENSIONS.md#output-profiles), [receiver target](../docs/CONTROL-EXTENSIONS.md#game-mode-receiver-buffer) and [confirmation](../docs/CONTROL-EXTENSIONS.md#audio-profile-status-20-bytes) |
| Recover AAC-ELD | Feature 27 | [Restart Audio](../docs/USB-CONTROL.md#restart-audio) |
| Volume | USB Audio Class, features 16 and 17 | [Hardware gain and authority](../docs/HOST-VOLUME.md) |
| Motion and primary earbud | HID reports 4 and 5, features 30 and 34 | [Head tracking](../docs/USB-CONTROL.md#head-tracking-preview) and [primary status](../docs/USB-CONTROL.md#primary-earbud-status) |
| Live heart rate | Feature 37 | [Opt-in USB session and sample expiry](../docs/USB-CONTROL.md#heart-rate) |
| Triple-press shortcuts | Feature 35 | [USB lease, event delivery and restoration](../docs/USB-CONTROL.md#triple-press-shortcuts) |
| Find nearby | Features 6–8 and 36 | [Earbud signal](../docs/CONTROL-EXTENSIONS.md#nearby-snapshot-24-bytes) and [case lease](../docs/USB-CONTROL.md#find-nearby) |
| Charging and battery | Features 28 and 33 | [Battery state](../docs/CONTROL-EXTENSIONS.md#detailed-battery-state) and [charge exception](../docs/USB-CONTROL.md#four-hour-charge-request) |
| AirPods update | Feature 26 and USB serial | [Transfer, targeting and reconnect](../docs/USB-CONTROL.md#airpods-update-transport) |
| Capture diagnostics | Features 31 and 32 | [Primary earbud reports](../docs/USB-CONTROL.md#optional-primary-earbud-diagnostics) and [microphone timing](../docs/USB-CONTROL.md#microphone-timing) |

Standard and diagnostic builds expose these controls over USB. For a phone
paired directly with the AirPods, use [routing status and handover](../docs/CONTROL-EXTENSIONS.md#explicit-routing-handover).
Only [legacy relay builds](../docs/CONTROL-EXTENSIONS.md#phone-transport)
wrap reports 2 and 3 over Bluetooth. A missing `clients` restriction in the
specification does not establish that a feature is available on a given build.

## Conventions

- Plain JSON, no dependencies. Integers are decimal; wire integers are
  little-endian. Named lists are ordered arrays of `{"name", "value", ...}`
  objects so every language keeps their order.
- Every `name` is the canonical lower_snake identifier: whole words named for
  what the value means (`change_listening_mode`, `send_att_request`), no
  clipped abbreviations. Established acronyms (ANC, AACP, USB, RPC, ATT, PME,
  EN 352, AAC-ELD, BLE) stay. Generators derive each language's casing from it.
  The `cli` names and the value names inside `settings[].domain` are the
  user-facing strings and keep their kebab-case.
- `settings[].index` is the bit position in each profile's capability mask.
  Only append settings; never reorder or reuse an index.
- Profiles list their writable controls by setting name; the generator turns
  that into the 32-bit mask.
- `layouts` describe typed feature payloads. A response has `size` and usually
  `version` (byte 0); a request has `request_size` and starts with its feature
  byte. `groups` hold named values for a field of the same name (`flags: true`
  marks a bit set, normally read from the `flags` field); `constants` hold
  sentinels and limits. Request layouts reuse their response's groups.

## Regenerating

```
python3 tools/gen_protocol.py          # rewrite the committed outputs
python3 tools/gen_protocol.py --check  # fail if any output is stale (tests and CI run this)
python3 tools/gen_protocol.py --kotlin PATH [--kotlin-package NAME] [--kotlin-object NAME]
                                       # write the Kotlin object for another repository
```

Outputs (committed, so the firmware build needs no extra step):

| File | Contents |
| --- | --- |
| `src/tinyusb/dongle_protocol_spec.h` | named constants, setting value validator, write predicates |
| `src/btstack/dongle_settings_spec.h` | setting catalog and per-model profile table |
| `tools/dongle_protocol.py` | the same data for the Python tools and the CLI |
| `protocol/generated/DongleControlProtocol.kt` | Kotlin constants for external clients |
| `protocol/generated/dongle_control_protocol.rs` | Rust constants consumed by NTPods |

The sample Kotlin package is `io.github.ripthulhu.airpodsdongle`. Existing
clients can supply their package name with `--kotlin-package` when generating
a standalone file.

## Updating NTPods

Use the root of the NTPods `dongle-only` checkout. Update the local generated
files first, then export to the Windows client.

```sh
python3 tools/gen_protocol.py
python3 tools/sync_clients.py --windows /path/to/ntpods
python3 tools/sync_clients.py --windows /path/to/ntpods --check
```

The export writes the Rust binding, test vectors, offline verifier and
`dongle-protocol.lock.json`. The lock includes hashes of the specification,
generator and exported text. Run `python3 tools/check_dongle_protocol.py` in
the NTPods repo to check its files offline. Run the final command above to
also detect a client pinned to an older specification.

## Golden vectors (`vectors.json`)

Concrete frames with their expected meaning, for every client implementation
to test against. Hex strings are raw bytes; enumerated values are spec names.

| Section | Each entry | Check |
| --- | --- | --- |
| `control_commands` | report-2 command `hex`, `valid`, decoded `fields` when valid | validate and decode |
| `control_status` | report-2 status `hex` and its decoded `fields` (one per published result code) | decode, or encode `fields` and compare bytes |
| `rpc_frames` | report-3 `hex`, `request_valid` (passes the request header check), decoded `fields` | validate and decode; covers every operation, phase and error code |
| `features` | typed feature `payload`; setting writes also give `setting` and `value` (name or integer) | encode and compare |
| `aacp_readback` | AirPods AACP packet `hex` applied to empty readback state, `expect`ed status fields | decode |
| `settings_sessions` | AACP `packets` with arrival times (ms), then the settings snapshot at `now` (`extended` selects `[2,1]`) | replay and compare bytes |
| `setting_values` | per setting, `valid` and `invalid` values | value-domain check |
| `phone_frames` | an RFCOMM byte stream, whether it is `valid`, and how many `requests` it carries | parse |
| `layouts` | a typed feature request or response `hex` for one `layout`, its `fields` (integer, value name, or list of flag names; omitted fields are zero) and, for some requests, `valid` | decode, or encode `fields` and compare bytes; validate requests |

The routing examples use revision 10 and a fresh nonce 123 to release, then
revision 11 and nonce 124 to request takeover. The layout vectors leave
`peer_address` zero. The [lifecycle test](../tests/playback_lifecycle_test.c)
checks the six address bytes against the firmware's selected device and rejects
reuse of nonce 123. See [explicit handover](../docs/CONTROL-EXTENSIONS.md#explicit-routing-handover)
for the steps on phones without Apple multipoint.

[Firmware tests](../tests/protocol_vectors_test.c) replay C fixtures generated
by `tools/gen_protocol.py --vectors-c`. The [Python tests](../tests/test_protocol_vectors.py)
cover the CLI and generated bindings. Add cases to `vectors.json` so firmware,
CLI and NTPods can test the same bytes.
