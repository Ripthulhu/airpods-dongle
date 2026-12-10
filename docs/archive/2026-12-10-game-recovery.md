# Game Mode and recovery investigation, 10 December 2026

## Starting evidence

The reported failures occurred on branch build
[`269272f`](https://github.com/Ripthulhu/airpods-dongle/commit/269272f8298c7a24625313a37ed9c70cbdf37dc5),
from [run 48382671785](https://github.com/Ripthulhu/airpods-dongle/actions/runs/48382671785).
Short sounds and a brief handoff to a directly connected phone could leave
audio silent or heavily distorted. Repeated pause/resume and turning Game Mode
off did not restore it; unplugging and reconnecting the dongle did.

These are user observations. No dongle or AirPods were attached to the build
environment during this investigation. The software regressions below establish
firmware defects, not that either defect alone explains the audible failure.

LibrePods main was rechecked at
[`23963b9`](https://github.com/Ripthulhu/librepods/tree/23963b9edb260006433498cea80f08b8b966def6).
The commits since the preceding comparison did not add a replacement native
audio recovery implementation. Its
[existing recovery findings](https://github.com/Ripthulhu/librepods/blob/23963b9edb260006433498cea80f08b8b966def6/android/AAC-ELD-RECOVERY-FOLLOWUP.md)
remain relevant to the distinction between producer shortage and retained work.

## Reproduced: delayed timer permits a false RTP gap

The existing pipeline fixture supplies real queued PCM and invokes extracted
production playback functions. Its delayed-timer scenario requires no manual
rewrite of the source debt:

1. Send 20 normal units; the twentieth submission occurs at 204 ms.
2. Service the 210 ms audio timer, earning one 480-frame unit of source credit.
3. Delay the following timer callbacks while USB continues supplying audio.
4. Run the normal worker at 250 ms. It consumes the existing credit and one
   retained audio unit; the recorded source clock still says 210 ms.
5. Submit at 254 ms. The old heuristic skips five outer RTP numbers even though
   more than 3,000 PCM frames remain queued and neither underflow nor loss has
   occurred.

The previous whole-unit-debt guard only saw its stale timer snapshot. Real
retained audio would repay that time when the timer caught up, so the gap was
not evidence of an omitted source unit.

Production playback now uses the ordinary pinned-SDK RTP sender. Accepted
packets advance outer numbering once; refused sends preserve header identity.
The inner Apple counter and sample timestamp retain their accepted-send-only
behavior, including through encoder resets on the same media channel.

This deliberately removes automatic skip inference. LibrePods can receive an
incomplete ordinary PCM read and emit no access unit. The Pico's ordinary PCM
shortage path pads the missing samples and emits a full unit. Treating its
underflow counter as equivalent permission to skip would count already-emitted
audio time again. The SDK's explicit skip API remains independently tested;
its removal is unnecessary, and the diagnostic event number stays reserved.

The regression checks consecutive headers after delayed timer service and
continues playback through another 100 units. Existing delayed-preparation,
delayed-submission, retry, stale-packet and encoder-refresh cases also exercise
the production path, including a build linked to the pinned SDK sender.

## Reproduced: cancelled recovery loses its own Suspend boundary

Both automatic recovery and the explicit restart command can send Suspend,
then lose their original source scope while the reply is still in flight.
The regression closes and reopens USB before accepting that reply.

The old request correctly becomes cancelled, but its accepted local Suspend
then falls through to generic peer-pause handling. That handler records the
already-new USB revision and waits for another endpoint edge. The user has
already resumed playback, so ordinary polling does not restart the sender.

The fix distinguishes the physical transport from the cancelled request:

- The old peer, signaling CID, endpoint and media channel must still match.
- An accepted intervening peer Start or Suspend prevents reconciliation.
- A confirmed local Suspend parks the same transport in the idle state.
- Current ownership and input demand authorize any fresh Start.
- The old request remains cancelled; it cannot report success or become a
  retryable request against a new source.

An AACP-only session change does not change the physical meaning of a confirmed
local stop. The full request still checks its original AACP session, ownership
epoch, microphone generation and encoder epoch. Actual media replacement
clears the pending response, including replacement that reuses numeric CIDs.

Negative cases cover no current input, lost ownership, peer Start/Suspend,
changed codec, changed peer and changed media connection. Reacquiring current
authority may resume playback through normal idle policy.

The same ordering is covered after a manual request has already timed out.
Its UNCONFIRMED phase formerly bypassed ordinary cancellation checks, so a
later USB change followed by the accepted reply could still lose the local
boundary. Late-signal handling now cancels a timed-out request whose original
scope is no longer current. A still-current timed-out request retains the
existing explicit retry behavior.

## Reproduced: cancelled Start leaves the endpoint already streaming

A related regression accepts the recovery Suspend, sends Start, then closes
and reopens USB before accepting that Start. The old request is cancelled and
its late reply correctly cannot start the sender. However, the Bluetooth stack
has already changed the physical endpoint to STREAMING.

The next idle poll used to request another Start. In the pinned BTstack,
`avdtp_start_stream()` accepts that request, but
`avdtp_initiator_stream_config_subsm_handle_can_send_now_signaling()` only sends
Start for an OPENED endpoint. For an already-streaming endpoint it clears the
pending flag without sending a command. Firmware then waits for a reply that
cannot arrive and reaches its three-second transition timeout.

The response is reconciled with the actual endpoint state, while keeping
the cancelled request and its old input invalid. A fresh, bounded Suspend on
the same media transport provides a confirmed stop before current idle policy
can authorize another Start. Sender work and idle restart remain blocked while
that cleanup is pending. An intervening peer pause retains its original USB
revision, and channel replacement cancels the old cleanup deadline. A newer
peer Start that already established a current sender is left running.

This behavior is based on the pinned SDK at BTstack
`eb0bb8b5ea6d234ccb940313b47f7a5c3b4e20ec`; it is not inferred solely from
the fixture's successful request return value.

## Software validation

The new timer-gap and cancelled-Suspend/Start regressions were first run
against the preceding implementation and failed at their expected assertions.
The fixes pass the focused production-function fixtures with ASan and UBSan.
The ordinary and low-latency idle/USB-verification variants are both covered.

The RTP integration suite also passes against the prepared, checksum-verified
Pico SDK. It inspects serialized headers, refused-send identity, sequence wrap,
source invalidation, stale-packet recovery and continued catch-up.

The full regression and release gates are:

```sh
python3 tools/gen_protocol.py --check
python3 tools/test.py --sanitize
python3 tools/test_rtp_sdk.py --sdk .sdk/pico-sdk --sanitize
python3 .github/scripts/package_firmware.py --self-test
python3 .github/scripts/publish_firmware_release.py --self-test
```

The local full run passed all 91 C configurations with ASan and UBSan.
Python ran 274 tests successfully, with three environment-dependent skips.
Generated protocol checks and both packaging/publication self-tests passed.

In the traced local executor, LeakSanitizer cannot attach; the local sanitizer
runs use `ASAN_OPTIONS=detect_leaks=0`. CI retains the normal sanitizer settings
and additionally runs the real FDK encoder/decoder, transport and radio tests,
both ARM motion configurations, and the existing codec memory gate.

## Other checks and remaining hardware work

The finite 9/10/11 ms clock conversions already preserve signed and fractional
source time on cancellation. Existing tests cover mode changes, microphone
activation, peer/session changes and clock rollover. No new failing case
required a Game Mode receive-buffer policy change.

The encoder's inner sequence and timestamp already survive a same-channel
restart and advance only on successful sends. A separate audio-ownership
snapshot is not missing from its cancellation path: ownership loss calls the
playback teardown synchronously and invalidates the encoder epoch.

The compact silence primer has real FDK decoder coverage for cold start,
retained musical history and subsequent music. It was not changed without a
failing decoder case.

Hardware acceptance should cover repeated short sounds, brief phone handoffs
while USB playback continues, and Game Mode on/off after returning. If failure
persists, capture the existing audio diagnostics while it is still broken,
before unplugging. A clean software suite cannot establish acoustic recovery,
actual receiver buffer occupancy or the absence of radio interference.
