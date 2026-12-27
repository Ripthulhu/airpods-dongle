# AirPods settings and model support

The [model profiles](../protocol/dongle-protocol.json) determine which
settings the Pico can write. Run `python tools/airpods.py settings` to see
what this connection reports, then check [names and values](CLI.md#setting-values).
The profile alone cannot guarantee a successful write. Some controls also
require a firmware version, a fresh baseline or a matching characteristic.

Existing feature-2 and cached-slot-6 snapshots keep their original 23 IDs for
installed NTPods versions that reject unfamiliar IDs. The CLI opts into EN 352
and Gain Swipe readback through feature-2 `[2,1]`; no Windows app update is needed
to keep its existing settings working.

## Conversation Awareness and Automatic Ear Detection

Both features work without a companion app or custom driver. They respect
the current audio owner and stop during known dongle calls or microphone
use. Neither changes host or AirPods volume.

Conversation Awareness adjusts PCM amplitude for USB playback and, on
legacy builds, relay music. Only a complete `04 00 04 00 4B 00 02 00 01 stage` report
from the current connection can change the speech stage.

| Report (decimal) | Playback amplitude |
| --- | --- |
| 1 | Begin at 25%. A repeated start preserves the quieter second stage. |
| 12 | Remember a possible start on this route. Keep amplitude unchanged. |
| 2 | Reduce to 15% during speech or after a recent 12 on this route. |
| 3 | Return to 25% if speech is active. |
| 4 or 6–10 | Discard a pending start and restore full playback amplitude. |

Pro 3 firmware 9B47 can start with 12 followed by 2, or cancel with 6.
The dongle waits less than two seconds for confirmation. Repeated 12s
cannot extend that window. Capture and ownership changes clear it.

Both channels ramp together over 150 ms when reducing amplitude and 500 ms
when restoring it. Speech attenuation expires after 30 seconds without an
active-stage report. The three stage levels are fixed in the firmware.

Automatic Ear Detection sends USB Consumer Pause and Play on wear changes.
Support depends on the player. Generic USB cannot track every manual media
action or identify a call using the host's own mic. Initial wear state can come
from the current connection's cache without sending a media action.
An ownership change or USB microphone session cancels the previous wear
pause, queued automatic commands and speech attenuation, even if playback
returns to the same USB device between checks. A stem press still waiting
for USB delivery expires on handoff. A press already sent still gets its
key release.
[Earlier Windows checks](releases/0.1.66.md) covered ear pause/resume and the
original single-level attenuation. The new stages have software regression
coverage. Windows and Linux listening checks are still pending.

## How settings reach the AirPods

| Setting | Requirements |
| --- | --- |
| EN 352 Protection | Pro 3 with a known scalar baseline. AACP `09/37` uses 1 for on and 2 for off. |
| Gain Swipe | Pro 2 or Pro 3 with a known baseline. The same encoding applies to `09/2F`. |
| Smart Routing and Allow Auto Connect | Model-specific toggles at `09/20` and `09/36`. The Pico's [reconnect policy](CLI.md#reconnect-policy) is separate. |
| Game Mode | Typed features 4 and 9 distinguish a request from confirmation. Feature 29 saves the target. |
| Loud Sound Reduction | ATT UUID `a48fec08-3921-43db-82aa-afbce8ebb4fb`, write support and exact readback of 0 or 1. |
| EQ | Opcode 63 and cache slot 7 require a current model and a fresh revision. |
| Hearing Aid and Media Assist | AACP and cache slots 2–4 check enrollment, fitting, mutual exclusion and mode confirmation. |
| Headphone Accommodations and Audiogram | A 140-byte PME subtype 2 record and Custom Transparency must preserve the existing fitting and related settings. |
| Hearing and Custom Transparency adjustments | Discover ATT characteristics and edit the full reported record. Read it back before confirming. |

## Hearing transaction details

Hearing Aid uses the received 11-byte `09/2C` record, preserving byte 7 enrollment
and changing byte 8 active state with 1/2. The `09/33` gate is shared: it is the OR
of Hearing Aid and the PME Phone/Media processing flags. It is not an independent
Hearing Aid switch. Enabling Hearing Aid also selects Transparency (`09/0D=3`).
Media Assist changes PME bytes 10/11, preserving the enrollment byte and all 128
curve bytes. On requires an enrolled, writable fitting and Custom Transparency
off. Off retains the guarded recovery rules without requiring a new fitting.

Legacy Headphone Accommodations requires clinical Hearing Aid and its shared gate
off, with PME enrollment 0 or 2. Sending PME sets byte 9 to 2, separately from
the expected received enrollment value. The nine stock curve blocks match
LibrePods' anonymous macOS captures. Audiogram normalization uses the validated
stored fitting; it never generates or installs a hearing test result. Preset
edits send PME then its coupled Custom Transparency curves and verify the fitting
and clinical guards afterward. Phone/Media switches preserve the existing curves.

Fitting UUID is `a4120005-95c5-4d6f-9098-0f0b41457e0a`; supported records are
104 bytes with prefix `02 {00|02} {60|64} 00`. Only enrollment 02 is writable.
Writers use `02 02 64 00`; readback can retain 60, so confirmation validates the
header and compares the 100-byte payload rather than inventing a prefix mismatch.
Curve and adjustment ranges mirror the native validators.

Custom Transparency UUID is `d5621cc1-f7ab-45db-9403-9eaf744d5390`. Valid 100/104-byte
little-endian float records retain all unedited bytes, including signed zero.
Own Voice requires the 104-byte form; coupled preset editing requires the reviewed
104-byte form. The separate four-byte inactive sentinel can establish Off while
enabling a clinical mode, but cannot serve as an editable tuning baseline.

All complex reads/edits acquire feature-10's workflow lease, fence generation and
selected peer, and discover characteristics by UUID. A lease never survives a
target change or gets reacquired midway through an edit. Readback polling is
bounded; writes are sent once. Partial application is reported as uncertain,
without replaying writes or overwriting a newer external choice.

## Deliberately unavailable

- The PPE cap level `09/38` has no verified range or setter.
- The Pico has no local nod or shake actions. `09/39` delegates stem controls only.
- The CLI and settings snapshots omit [heart rate](USB-CONTROL.md#heart-rate).
  It requires a separate USB request.
- The CLI cannot edit hearing thresholds, read protected calibration, enroll
  a hearing test or start a self-check. [Saved diagnostic results](CLI.md#read-stored-results)
  and [hearing backups](CLI.md#hearing-profile-backup) are read-only.

Model and received-record gates remain authoritative. Exposing a command does
not establish support on every AirPods model, firmware or host audio path.
