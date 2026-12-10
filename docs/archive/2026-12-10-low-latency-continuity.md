# 15 ms Game Mode continuity follow-up, 10 December 2026

## Report and investigation baseline

The follow-up report describes normal playback with Game Mode disabled, but
persistent stretched or fragmented sound after a glitch or a short pause at
the 15 ms target. Turning Game Mode off improves intelligibility without
restoring clean audio. Keeping it off and pausing for longer allows normal
playback to return.

The code baseline for this investigation is 0.1.75,
[`d40825d`](https://github.com/Ripthulhu/airpods-dongle/commit/d40825dd7dc905abe616b143dca8eb4b8023bafc),
on `firmware/librepods-port-20261209`. Its ordinary RTP numbering and cancelled
Suspend/Start reconciliation fixes remain in place. No new hardware diagnostic
capture accompanied this report, and no dongle or AirPods were attached to the
build environment. The findings below establish sender defects; they do not
identify the AirPods' internal concealment behavior or prove acoustic recovery.

## Reproduced: a short pause batches beyond the receiver target

`tests/playback_pause_test.c` uses the production USB input transition, timer,
PCM, encoder publication and packet submission functions. Before the fix:

| State | Accepted packet times | Audio units per packet |
| --- | --- | --- |
| USB playing | 80, 90, 100 ms | 1 |
| USB closed, Bluetooth still running | 120, 140, 160 ms | 2 |
| USB reopened | 310, 320, 330 ms | 1 |

Each unit represents 10 ms. USB closure selects the idle batching policy even
though the Bluetooth media stream and the 15 ms receiver target remain active.
The ordinary idle policy waits about a second before requesting Suspend, so a
short pause does not establish a fresh transport boundary. No recovery or
encoder reset occurs in the reproduced sequence.

The fix caps the packet at one unit while 15 ms may remain applied. It covers
the silent tail, queued low-target writes, relay handoffs, and an Off request
whose normal-buffer confirmation has not arrived. A fresh normal-buffer report
releases the cap. The 60 ms configuration retains its existing grouping.

The regression fails before the change at the assertion that each packet's
duration and spacing fit the live target. It passes afterward with one unit
every 10 ms through USB close and reopen. Additional cases check that a pending
idle packet is cancelled on resume without rewinding accepted RTP timestamps
or Apple audio-unit counters.

## Reproduced: small delays accumulate without recovery

`tests/usb_low_latency_timing_test.c` runs the full release configuration:
15 ms target, fixed PCM pacing and explicit USB feedback. After warming the
sender, it permits a successful packet submission every 12 ms. Each accepted
packet still contains only 10 ms of audio.

On the preceding implementation, 180 ms of this schedule delivers 150 ms of
audio. All source PCM remains accounted for, with no underflow or discard and
no individual send gap above 12 ms. The local queue and source debt remain
below the older recovery thresholds. Returning to one accepted packet every
10 ms preserves the lost phase; regular delivery alone cannot refill it.
Allowing faster submissions does repay it using the actual queued PCM.

This distinguishes accumulated lateness from the false RTP gap inference
removed in 0.1.75. Queued audio is not missing audio. The fix leaves wire
numbering consecutive and measures accepted packet duration against elapsed
time instead of manufacturing packet positions.

At a confirmed 15 ms USB target, the new check permits a 15 ms catch-up window
after accepted-send deficit exceeds 15 ms. If real extra submissions repay the
deficit within that window, playback continues. If it stays excessive, the
existing `playback_transport_stale` path requests a confirmed Suspend/Start.
The encoder is reset only through that established transport recovery path.

The check excludes priming, microphone use, phone/call input, pending target
receipts and intentional clock adjustments. Sender-generation changes retire
the old measurement and catch-up deadline. An already-latched transport
failure survives a Game Mode Off request until recovery handles it.

Negative controls cover a 30 ms gap whose retained PCM catches up within the
grace period, shorter repaid jitter, and the same small-delay sequence with
60 ms and 150 ms buffering. These cases do not request the new recovery.

The simple receiver FIFO in the fixture is a timing oracle. It does not model
AirPods packet-loss concealment, proprietary receiver clock recovery, radio
delivery delay or final acoustic latency. A local accepted send is not proof
that the AirPods received that packet on time.

## Why Off and a longer pause behave differently

Off changes the receiver-buffer request and may perform a finite refill. It
does not itself establish a new encoder/decoder boundary. A sufficiently long
USB pause can complete the ordinary idle Suspend; the next playback request
then reinitializes the encoder and issues Start. This code distinction matches
the reported difference between Off alone and Off followed by a longer pause,
without proving which receiver state caused the audible distortion.

## Diagnostics and validation

Trace event 14, `usb_phase_deficit`, records the accepted-audio deficit in
microseconds and the time it stayed over budget. It uses the existing 512-byte
trace and does not add formatted logging to the packet path. Existing sticky
USB recovery diagnostics identify the subsequent `stale_send` decision.

The older armed late-packet probe retains its 29 ms threshold and active-USB,
single-unit scope. It cannot directly capture the former idle two-unit cadence;
do not treat absence of that probe event as proof that no 15 ms failure occurred.

The host suite and pinned-SDK runner now include both new release-configuration
fixtures alongside the existing 60 ms controls. Failing-before assertions were
reproduced before applying the production fixes. The pinned integration uses
the checksum-verified SDK sender to inspect serialized RTP headers, including
accepted numbering, refused-send identity and wrap behavior.

The final local host run passed all 94 C configurations with ASan and UBSan.
Python ran 274 tests successfully with three environment-dependent skips.
The pinned-SDK integration passed its original controls and both new release
fixtures. Generated protocol, packaging and publication self-checks passed.
ARM compilation, codec memory reserve and the remaining firmware gates run in
CI against the pushed commit; these local results do not replace those gates.

Relevant commands are:

```sh
python3 tools/gen_protocol.py --check
python3 tools/test.py --sanitize
python3 tools/test_rtp_sdk.py --sdk .sdk/pico-sdk --sanitize
python3 .github/scripts/package_firmware.py --self-test
python3 .github/scripts/publish_firmware_release.py --self-test
```

In the traced local executor, sanitizer runs use
`ASAN_OPTIONS=detect_leaks=0` because LeakSanitizer cannot attach. CI keeps its
ordinary sanitizer settings and runs the real codec checks, radio/transport
checks, both ARM motion configurations and the codec memory reserve gate.

For a physical retest, compare ordinary playback, sustained 15 ms Game Mode,
short pause/resume, and Off after any audible failure. If the problem persists,
capture it before a long pause or unplugging clears the state:

```sh
python tools/audio_diagnostics.py --seconds 60 --output game-recovery-0.1.76.jsonl
```

Use the updated script from the same commit to decode event 14 by name. Record
when the sound first becomes wrong, when Off is selected and when it recovers.
The existing `restart-audio` command remains a useful separate experiment;
its success confirms a new submitted program packet, not clean audible output.
