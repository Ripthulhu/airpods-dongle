# USB Game Mode transitions

Start with the [receiver target](#game-mode-receiver-target), [packet pacing](#fixed-pcm-packet-pacing)
and [USB feedback](#asynchronous-usb-playback). For hitches during steady
playback, check [sender waits](#hitches-during-steady-usb-playback),
[background scanning](#background-case-scanning) and [radio priority](#game-mode-and-a2dp-scheduling-priority).
The [earlier designs](#previous-builds-and-measurements) document older builds.

## Game Mode receiver target

The default is **60 ms**. The [CLI](CLI.md#game-mode-receiver-buffer) saves
15, 30 or 60 ms on the dongle while idle. The preference survives power loss,
peer changes and reconnects.
The Game Mode switch still starts off. All three targets use the same 50 Hz
motion cap and packet pacing in the standard build.

The target does not measure end-to-end latency. The Pico waits for a fresh
delay report after the write. Above the target it keeps sending one
packet every 10 ms and lets the AirPods drain the excess. Below the target it
uses a bounded refill. Off requests 150 ms. The Pico separately targets a
20 ms USB queue and allows 60 ms for individual transport stalls in Game Mode.

The above-target path performs no source-clock correction, so it accepts
a fresh valid delay report even when the hypothetical difference exceeds
500 ms. The report still has to follow the current target write within the
existing two-second window. Zero, `0xffff`, stale revisions and pre-write
reports remain invalid. The 500 ms correction limit still applies to the
legacy pacing build and normal-buffer restoration.

Several reports can arrive before the next playback poll. The latest
valid reply within the window confirms that write even if a zero or an
invalid value follows. A different plausible reading after the deadline
cancels the pending clock adjustment. The raw diagnostic still shows the
latest reading. Opening the microphone during a USB buffer check requires
a fresh 150 ms write and a reply for that capture.

When Game Mode is already requested and the first owned USB stream has no
confirmed target, the Pico prepares normal buffering after the opening
silent packets. It finishes the measured refill before counting the 500 ms
of steady playback needed for the selected target. Enabling Game Mode during established
playback still uses the direct switch.

An accepted AVDTP Suspend retires the previous delay report. If the buds
had already received the low target, the Pico restores 150 ms on the resumed
stream. A short pause that leaves AVDTP running retains a confirmed low
target. If USB stops during the initial refill, the Pico can measure again
on resume.

On the same running Bluetooth stream, replacing a sent warm-up request
uses the one automatic retry. Cancelling an unsent request leaves that
retry available. A USB reopen retires evidence from the previous input.
An interrupted final write keeps its two-second reply window, timed from
transmission, before Restart Audio becomes available. A real Suspend and
Start allow fresh recovery.

If Suspend interrupts a switch to Off, the Pico cancels the queued write
or retires the outstanding report. It lets USB playback start and warm up
before sending 150 ms again. Only a report following that send can finish
the repair. Microphone recovery also discards reports from the
stopping stream. An explicit disconnect closes the link even if the
normal-buffer request fails or times out. The next eligible connection
to the same pair retries the unconfirmed restore. Turning Game Mode
back on during a USB refill lets the refill and settling interval finish
before the lower target is requested.

Off cancels a queued Game Mode request before the next Bluetooth send
grant. When a pending write times out, the sender frees the single AACP
buffer-command slot before queuing a replacement. A low target already
sent to the AirPods still requires restoration.

On a phone-to-PC return or a resumed USB stream that needs restoration, the
Pico sends the opening silent packets before requesting 150 ms. It refills
the shortfall and waits for 500 ms of steady playback before requesting
the selected target. A zero report can trigger a provisional refill but cannot confirm the
restore. The Pico checks again on the same live stream. See
[USB return and recovery](AUDIO-CONTINUITY.md#usb-return-and-recovery).

Restart Audio gives a failed 150 ms restore one more opportunity after
a confirmed media stop. If Start fails on USB, a [same-channel retry](USB-CONTROL.md#restart-audio)
can resume the sender before the deferred restore. The Pico still needs a
fresh 150 ms reply on the warm stream before reapplying Game Mode. If a
late Start succeeds and the input then changes, the Pico confirms another
Suspend before starting the replacement input on that channel.

On USB, a sustained deficit after the catch-up interval while settling, or
a fresh zero when verifying a retained target after Start, can request one
more normal-buffer measurement before Game Mode. This uses the current
encoder and control session. A single delayed packet is insufficient.

During ordinary stereo playback with the microphone closed and normal buffering
confirmed, the Pico can temporarily keep one extra 480-frame audio unit while
waiting for a Bluetooth send grant. This uses the existing PCM ring and requires
an accepted send within the preceding 80 ms. The steady USB reserve stays at
960 frames. A longer stall still invokes stream recovery.

One Pixel 10 Pro XL trial on AirPods firmware 9B47 measured 46.6 fresh poses
per second with a 15 ms target and a 50 Hz accessory request. That trial used
the phone controller's low-latency scheduling. The Pico uses its existing .0076
A2DP priority and requires its own measurement of pose rate, audio continuity
and end-to-end delay. For a local comparison with legacy pacing and a 30 Hz cap, configure with
`-DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=OFF`.

In the earlier native USB pipeline fixture, restoring a modeled receiver from 15 ms
to 150 ms took about 1.2 seconds across two jittered USB runs. The modeled
receiver stayed fed and the test observed continuous AAC-ELD timestamps.

## Fixed-PCM packet pacing

Starting with 0.1.74, the release uses fixed-PCM packet pacing for USB AAC-ELD
and [explicit USB feedback](#asynchronous-usb-playback) through the host's USB
Audio Class 2 driver.

During a live USB AAC-ELD switch, each packet carries 480 stereo frames at
the original pitch. The standard sender leaves draining to the AirPods.
Only the legacy build uses a temporary 11 ms interval to drain the receiver.
Switching Off can send a packet every 9 ms to rebuild normal buffering.
Each accepted packet advances the media timestamp by 480. After a refill
the sender returns to the ordinary 10 ms cadence.

A manual Off switch normally consumes consecutive input. If fewer than 12 ms
of PCM remain, the sender can reuse a matching 5–50 ms stretch of recent
audio at its original speed. Both channels use the same splice and a 4 ms
crossfade. The sender searches the existing PCM ring and encoder workspace.
It requires recent USB input, checks the stream owner again after the search,
and waits for new input between splices. A very short queue may wait up to
12 ms from the packet deadline for fresh samples. If the source stops or the
sender loses too much receiver reserve, the adjustment ends early. Background
refills retain their conservative reserve guard.

The low-queue regression starts the modeled receiver at 70 ms. For each of
two stereo tone pairs it reached the 150 ms target within one 10 ms packet,
with continuous output and stable pitch on both channels. The same test checks
pitch and level when ordinary pacing resumes. On hardware, listen especially
to sharp attacks during the low-queue refill, and check the receiver report
and splice count after switching Off.

## Asynchronous USB playback

All three 48 kHz stereo formats in the release share asynchronous playback OUT
and explicit feedback IN (0x86). The Pico reports a 16.16
fixed-point average in samples per 1 ms USB frame. The feedback endpoint uses
a 1 ms polling interval for Windows compatibility. The Pico estimates the queue
after each stereo encode unit (480 frames, nominally 10 ms). At feedback
transfer completion, the USB side reads that estimate for the next transfer.
The host distributes fractional demand across packets. For example,
47.953125 asks for three fewer samples over 64 frames.

Steady USB AAC-ELD uses the filtered PCM queue depth to request 48 samples per
frame, or about 977 ppm above or below that. The Pico plays that PCM at unity.
Opening a playback alternate starts at nominal demand. Priming, Game Mode
adjustments, loss of a usable queue reading, and a stopped audio stream return
feedback to nominal. Speaker volume and the microphone keep their existing controls.

The target is 960 stereo frames (20 ms) remaining after the encoder takes its
input. This reserve covers late USB delivery. In a host simulation with
repeated 16 ms delivery delays, the worst 30-second run at that target needed
15 zero-filled frames. Reducing the target by just 1 ms raised that count to
63. A 768-frame (16 ms) target needed 879 in its worst run.
Updating feedback on USB completion removes the wait for a separate publishing
timer. The reserve, the encoded frame duration and the AirPods' receiver buffer
still contribute to playback latency.

## Hitches during steady USB playback

Three recorded USB bursts crossed the 3,840-frame backlog limit by 5, 22
and 94 stereo frames. Each triggered the same recovery as a prolonged
stall, including a Bluetooth stream restart. Active USB AAC-ELD now uses
up to one extra 480-frame access unit (10 ms) in the existing ring before
trimming. This extra room leaves both the USB queue target and receiver
target unchanged. Overwriting unread PCM or exhausting the extra room still triggers
recovery. The pipeline regression replays all three bursts and checks that
the sender delivers every frame without a restart.

During confirmed USB Game Mode playback the bitrate controller also
checks how much time the sender spent waiting for Bluetooth. A 44 ms wait
followed by a 54.7 ms gap between submissions leaves less than 10 ms of
the 60 ms transport budget. Repeated, distinct waits like this can lower the bitrate
one step even when they straddle a one-second observation boundary. An
isolated wait still allows the stream to keep its current bitrate.

When USB recovery cancels a queued AAC-ELD packet, the trace records
`usb_cancelled_grant` with the pending Bluetooth wait and the transport
budget in milliseconds. This stops the clock before waiting for Suspend.
On a warm, steady stream with no USB loss, a backlog restart counts a
wait over 20 ms once. A wait beyond the transport budget also feeds the
same bitrate fallback as a late successful send. Time spent waiting for
the encoder alone does not count. The 20 ms USB reserve remains 960
stereo frames at 48 kHz.

The audio trace records long gaps between controller credit returns on the
selected AirPods connection. Use the timestamps and batch sizes alongside
the sender trace and a listening check. A returned credit cannot establish
when either earbud played the audio. See [Audio continuity](AUDIO-CONTINUITY.md).

### Background case scanning

During a PC Game Mode listening test, pausing passive Bluetooth scanning
reduced controller credit gaps of 40 ms or longer from 295 to 17 in about
90 seconds. Restoring scanning brought the count back to 307. In a separate
three-minute run the listener reported clean playback until scanning resumed.

The dongle pauses background BLE discovery as soon as it owns the route
and detects PC audio, including before Bluetooth playback starts. This
applies with Game Mode on or off. There is no need to wait for a late
packet. Fresh music after a quiet passage pauses scanning again. The
controller's internal Classic channel survey operates independently.

The dongle keeps the pause across a Game Mode switch and its own brief
Suspend and Start during automatic USB recovery on the same route.
While scanning is paused, Nearby Finder, case battery and lid updates
that depend on advertisements must wait. A microphone session or device
search can independently keep the scan paused.

Idle scanning uses 30 ms every 300 ms. While another device owns the
audio, automatic return can still request 50 ms every 60 ms to collect
idle reports. The burst ends after 1.5 seconds without a fresh report.
A brief interruption cannot reset the ten-second burst budget.

A closed USB audio stream releases the deferral immediately. If the host
keeps the stream open, one second of digital silence counts as a pause.
During ordinary playback, samples at or below 4/32768 also count as silence.
An equally long silent passage in a track has the same effect.

### Game Mode and A2DP scheduling priority

On the .0076 radio, Game Mode automatically requests high scheduling
priority for the selected, authenticated AirPods connection during USB
AAC-ELD playback. An eligible local or peer AVDTP Start can submit the
request before streaming starts. Enabling Game Mode during a stream can
also request it. Audio continues while the radio processes the command.
The request lasts for the eligible stream, including sessions longer
than five minutes.

Switching Game Mode off, suspending or closing the stream, or losing the
eligible route releases priority. Resuming eligible playback requests it
again. The Bluetooth stream can stay open while Windows sends silence,
so a paused player alone does not prove that AVDTP has suspended.
USB typed feature 25 exposes the most recent command result and transition
reason. [Feature layout](CONTROL-EXTENSIONS.md#a2dp-source-priority-usb-typed-feature-25)

The vendor command is `Write_A2DP_Connection` (`0xFD1A`). Its four
parameter bytes are the little-endian classic connection handle, priority
(`1` for A2DP, `0` for ordinary scheduling) and direction (`0` for
the dongle acting as the source). A successful Command Complete contains
only the opcode and status. Match it to the single outstanding request.
Record the confirmation for both enabling priority and restoring normal
scheduling. There is no independent readback of the scheduler in this test.
[Infineon guidance](https://community.infineon.com/t5/Knowledge-Base-Articles/Bluetooth-Scan-Operation-and-A2DP-Streaming-in-CYW43xxx-Devices/ta-p/735062)

In the three-minute PC listening test, the radio accepted high priority
before the fresh stream start. All 179 samples showed high priority and
255.2 kb/s AAC-ELD. The listener heard no hitches and the sender recorded
zero recoveries or radio flushes. We observed no credit-return gap of
60 ms or longer in 172.6 seconds of usable steady trace. The ordinary
reference also had zero marked hitches, with five such gaps and a different
receiver-reported delay (56 ms versus 45 ms). The high-priority capture
lost two trace events. These runs establish compatibility on the tested
link and leave the size of any audible benefit open.

## Previous builds and measurements

These observations describe the versions and test conditions identified
below. The current sender uses [fixed-pitch playback](#fixed-pcm-packet-pacing).

### Earlier variable-speed transition

In 0.1.73, the default build used the ordinary USB sample-rate converter
to change playback speed briefly when switching Game Mode. On that path the AirPods receive
48 kHz stereo AAC-ELD in 480-frame packets. To fill the receiver buffer the
dongle sends those packets closer together and uses fewer USB source frames
per packet. To drain it, the dongle does the reverse. At the nominal 9 and
11 ms intervals a steady 1 kHz tone briefly becomes 900 or 1100 Hz. When the
adjustment finishes, the same filter resumes its normal rate with its sample
history and fractional position intact.

On entry the converter consumes 432 or 528 USB frames. Subsequent packets
smooth the difference between actual USB arrivals and the source frames
already consumed, keeping the rate between 384 and 528 input frames per
480 output frames. Real packet submissions determine when the adjustment has
finished. If a refill falls behind real time long enough to threaten the
receiver reserve, the dongle returns to normal pacing and reports the failure.
The actual delay reported by the AirPods and the previous silence trace are
documented below.

The pipeline regression starts with the 64 ms receiver reserve from the PC
capture. It counts only packets the simulated transport accepts and drains the
receiver at 48 kHz between arrivals. With a modeled 1 ms filter cost and
6.0–6.3 ms encoder cost, restoring the 150 ms target takes about 0.76 s.
The simulated receiver has 140–160 ms buffered at completion and never runs
out of samples. A separate 10.72 ms workload is too slow
to build a reserve. In that case the firmware abandons the refill early enough
to sustain normal playback in the fixture. Live radio scheduling and audible
continuity need a listening check on the candidate.

### Earlier pitch-preserving implementation

Version 0.1.61 replaces the live USB transition's 0.9/1.1 PCM sample-rate
conversion with bounded waveform-similarity overlap-add. The existing receiver
buffer commands, finite 9/11 ms packet pacing, RTP accounting, controller policy
and 48 kHz stereo AAC-ELD format remain in place. The first unit consumes
432/528 source frames per 480-frame encoded unit. Later units follow actual USB
arrivals, retaining odd-frame and clamped debt, so encoder load does not quietly
accumulate or discard source audio. Consumption is bounded to 384–528 frames;
the final return to normal consumes 480.

The former conversion demonstrably changed a 1 kHz source to 900/1100 Hz.
Android's native encoder changes packet pacing while reading unchanged samples
on demand; its buffering cannot be copied directly into this fixed-rate USB
pipeline.

#### Implementation and ownership in the pitch-preserving builds

In 0.1.67, Game Mode preserved both the controller-confirmed packet mask and
the normal 200 ms controller flush timeout. It changed the receiver's 60/150 ms
target and finite audio clock correction without adding 3-Mbit EDR exclusions.
Startup confirmation and outstanding controller-command restoration retain
their owner, epoch and late-reply fences. This policy change leaves the USB
transition and PCM processing below unchanged.

`playback_tempo.h` chooses shared stereo waveform offsets in 240-frame hops.
Its bounded search includes a 2400-frame lag span to cover deep bass. It uses
adjacent sample pairs rather than a mono sum, preserving opposite-polarity
stereo. Quantized, scaled samples are used only for correlation; selected audio
is copied again from the original float ring, filtered at the retained fractional
phase, and delivered to the existing Q31 encoder input. No S16 stage is added to
audible PCM. Normal playback continues through the existing resampler.

The correlation and selected-audio views share the previous resampler workspace.
There is no new heap allocation. Preparation snapshots correlation data under
the producer lock, searching runs outside both producer and Bluetooth locks,
and selection reacquires the producer lock briefly. Before consuming input,
the worker checks its encoder epoch, exact source/connection scope, read cursor,
fraction, PCM generation, retained history and required future input. Rendering
then runs unlocked. Only a current, successful encoder job commits the next
overlap state. A reset or overwritten/trimmed/zero-padded timeline invalidates
history. Source-time credit retains fractional and negative balances across
clock changes. From 0.1.70, a preparation deadline advances by 9/11 ms from the
scheduled time. Brief lateness can be recovered one unit at a time within four
intervals (at least 40 ms). A longer gap cancels a slow adjustment. A fast
adjustment resumes from a fresh deadline and still has to earn its lead from
actual submissions. A slow adjustment cannot finish on a send that is at least
one interval behind its next preparation deadline.
Cancellation and reversal retain the finite, actual-sent-frame drift target.

Direct USB AAC-ELD sends one 480-sample access unit per RTP packet in both modes,
matching LibrePods' native encoder.

Both 0.1.69 and the first 0.1.70 preview reset the RTP timestamp and AAC-ELD
access-unit sequence when reopening the encoder. Bluetooth media recovery can
suspend and resume on the same channel, where BTstack keeps the RTP sequence
number. The November 23 preview trace showed the RTP timestamp jump backward
across such a recovery while the connection stayed up. LibrePods preserves both
media counters on a feeding reset. The dongle now initializes them when a new
media channel opens and keeps them through an encoder reset alone. In 0.1.77
an accepted USB AAC-ELD Suspend followed by Start also resets the RTP sequence,
media timestamp and Apple unit number together.

The final unit blends the carried waveform back to the exact normal fractional
FIR timeline. A splice is not mathematically transparent for all signals: a
short bass-envelope change can remain, although it avoids the former 10% pitch
bend. Do not describe synthetic pitch checks as listening acceptance.

Delay corrections above 500 ms are rejected before changing the sample clock,
matching Android's finite-work admission bound. This does not reject the
steady above-target path, which leaves that clock unchanged. The existing
ten-second safeguard remains.

### Earlier 60 ms entry and USB feedback tests

The 60 ms comparison build parks PCM in the Pico while the AirPods' receiver
buffer drains. A 150 ms delay report calls for a 3,840-frame adjustment.
A 178 ms report calls for 5,184 frames. The firmware uses all
8,192 stereo frames of the allocated ring for USB ELD. Each 480-frame encoder
read must leave room for at least 960 arriving frames. At the high-water mark
the sender can therefore take a unit with 7,712 frames queued. The separate
steady target remains 960 frames of audio after a read.

Once normal packet pacing resumes, the explicit-feedback
build requests 47.75 stereo frames per USB millisecond while this extra queue
exceeds 120 frames above the 960-frame target. At nominal clock rates, the host
sends one 47-frame packet and three 48-frame packets. The encoder continues to
take 480 consecutive frames per unit. A new adjustment or an unusable queue
reading clears the drain request. A stale snapshot expires after 50 ms.

The sender regression models a host applying feedback immediately and one with
32 ms of USB transfers already queued. With jitter in delivery, the filtered
post-read queue returned to within 2.5 ms of its 20 ms target in 14.80 and
14.82 seconds respectively. The same models with only the original 977 ppm
drift correction took 74.46 and 74.47 seconds. All PCM samples reached the encoder in sequence.
A host ignoring feedback retained the extra queue through a 24-second run with
continuous output. Switching Off during the drain also preserved the stream.
The host can also buffer audio upstream. End-to-end acoustic latency requires
a separate measurement.

On the Windows PC dongle, two live Game Mode cycles completed with one write
per switch. The AirPods requested 4,512 and 3,696 frames on entry. The filtered
USB queue settled within 2.5 ms of its 20 ms target in 23.3 and 18.0 seconds
after the respective On adjustments, and 11.2 and 6.9 seconds after Off.
Both cycles had zero active dropped or zero-filled frames and zero timeline
recoveries. The listener reported clean playback through the first cycle.
The 5,184-frame entry passed in the native regression. Linux host feedback
behavior still needs a hardware check.

On the Windows PC dongle, the earlier 8 ms polling build enumerated its feedback pipe,
but a 20-second trace contained 19,990 playback packets of exactly 48 frames
and no completed feedback reports. Changing only the three playback alternates'
polling interval to 1 ms, with the original 8 ms publishing timer still in
place, yielded 20,000 feedback values in 20 seconds. Windows
sent 909 packets of 47 frames and 19,090 packets of 48 frames. The listener
heard clean audio through both Game Mode switches. With little PCM queued,
the sender completed the Off refill in 845 ms, with zero new active dropped
or zero-filled frames and zero timeline recoveries. Receiver fill is inferred
from packet timing. Linux host behavior and acoustic latency still need measurement.

At 48 kHz, the full-speed endpoint accommodates 47–49 stereo frames per packet.
Supplying the entire 9 ms Game Mode refill from USB would require 53.33 frames
per millisecond. Receiver buffering therefore stays in the Bluetooth sender.
See the [USB Audio 2.0 data formats specification, section 2.3.1.1](https://www.usb.org/document-library/audio-devices-rev-20-and-adopters-agreement)
and [Windows USB Audio driver documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/usb-2-0-audio-drivers).

For hardware validation, check enumeration and all playback formats on both
hosts. Capture feedback IN and actual PCM OUT packet sizes together during
steady playback, pause/resume and both Game Mode switches. Check queue depth,
volume and simultaneous microphone operation on each host.

### Earlier validation

The November 16 PC report found crackle and a short interruption in both
directions despite clean steady Game Mode playback. One repeated On/Off check
added 432 active dropped frames, 3,010 discarded source-debt frames and one
timeline recovery, with no USB packet errors or controller flushes. A separate
worst-cost model (7.93 ms AAC plus 3.30 ms tempo on every unit, not an observed
average) reproduces recovery when restoring the normal receiver target.

The 0.1.68 candidate sums each fine-search reference energy once and
filters four output frames together without changing each frame's tap order.
It retains the selected waveform, PCM precision, receiver targets, clock policy
and existing static workspace. A scalar pre-change oracle checks identical Q31
output, selected lags and history across 600 broadband, quiet, silent and
fractional-phase entry/exit/reversal jobs. On the same PC Pico at 250 MHz, the
RAM-only four-profile benchmark reduced mean fractional-phase processing from
3.277/3.306 ms to 2.943/2.964 ms (9/11 ms intervals). Whole flash was compared
before and after both runs and remained unchanged; 0.1.67 was restored. These
synthetic timings exclude the encoder, radio and normal interrupts. Listening
acceptance remains pending; arithmetic equivalence and a lower CPU cost do not
prove sufficient throughput for every signal or host.

That first listening repeat still failed, adding 314 active dropped frames,
88 zero-filled frames and two recoveries. The 0.1.69 candidate therefore splits
preparation into bounded chunks, releasing PCM exclusion between groups of 256
source positions so the USB timer can run. The previous preparation could mask
interrupts for about 637 microseconds; USB servicing is scheduled every 500.
The pinned USB device driver uses a single-buffered OUT endpoint, so a missed
host transaction before its callback need not increment bad-packet counters.

Every reacquisition validates the original encoder/source scope, cursor,
fraction, generation, history and required future input. Invalidated work cannot
consume replacement PCM or publish an encoder job. Post-read validation, clock
debit and job publication are atomic under one short exclusion. An unowned
route is rejected before reading PCM. These changes preserve the waveform math,
existing static workspace, receiver targets, clock policy and volume handling.
Real interrupt timing, USB-frame conservation and listening acceptance remain
pending; host checkpoint tests establish service opportunities and fencing.

`tools/test.py --sanitize` includes actual-production-path waveform tests for
unequal and opposite-polarity stereo, deep bass through treble, low-level float
precision, transitions, reversal/cancellation, retained-history races and USB
buffer accounting. Clock/stall and volume regressions remain in the same runner.
The ARM build must also pass the linked codec/PCM32/.0076 identity and 64 KiB
runtime-reserve gates. Resource limits must not be lowered to admit this change.

CPU timing is measured separately on a Pico 2 W at the production 250 MHz clock
using an SRAM-only, synthetic-input benchmark. Its result must be combined with
encoder and scheduler cost; it does not establish radio delivery or acoustic
latency. The working flash image and pairing storage are compared before/after
the test and the board returns to its existing flash firmware. The frozen DSP
header measured at most 660 µs preparation, 1265 µs search, 140 µs selection and
1231 µs fractional rendering across four 100-unit profiles: a conservative
3.296 ms sum. The producer lock covers preparation and selection separately;
search and rendering run unlocked. These are synthetic timings, not a bound on
all interrupts or radio scheduling. Production-path tests also model 3.37 ms
DSP plus 6.0–6.3 ms encoder work, USB ticks, a 40 ms stall and an insufficient
throughput case that must fail finitely rather than claim a completed buffer fill.

Code `52a0bf8` passed the PC listening check on 2026-11-17: paused-phone button
takeover and both Game Mode transitions sounded clean, with no menu errors.
A 22.31-second switching window retained ownership/session/generation/PCM32,
with active drop/zero, USB errors, discarded debt, recoveries and flushes all zero.
Normal Off and confirmed On are observed; the later Off request is captured
restoring and its settled menu result is user-reported. The startup-drop count
persists, so the zero active counters are not a diagnostic reset. Later manual
reconnects are outside that window. Acoustic latency was not measured.

Hardware music, both transitions, rapid toggle, pause/resume, volume and weak
signal checks are required before calling the preview accepted. Exact source,
test, binary, benchmark and deployment receipts belong with the release.

On November 23, the 0.1.70 recovery preview stayed silent with the same
Bluetooth owner and advancing RTP timestamps. In 13.985 s, Windows supplied
671,136 PCM frames and the controller reported 1,398 packet completions, with
no recorded PCM losses or controller flushes. Controller completions cannot show
whether the AirPods rendered the audio. Pausing and resuming restored sound
without replacing the connection.

During silence, the last delay report was zero. The Off request could not
confirm normal buffering. A later Off retry during audible playback transmitted
150 ms and received a fresh 110 ms report, initiating a 9 ms clock adjustment.
The firmware kept the earlier failure latched even after a fresh Off report.
The explicit Off path now clears the old failure on fresh confirmation. A failure
in the current clock adjustment can still surface. This addresses status and
restoration bookkeeping. The cause of the silent AirPods stream remains open.

### PC Game Mode Off investigation, November 23

The motion-capable 0.1.70 preview reproduced silent playback with the motion
reader closed. The dongle sent the 60 ms request, received a fresh delay report,
and completed its entry clock adjustment in 824 ms. On exit it sent the 150 ms
request, received a fresh 64 ms delay report, and began the 9 ms refill.
It sent 447,840 stereo frames in 10.003 seconds, equivalent to 9.33 seconds of
audio at 48 kHz. The receiver needed an 86 ms gain. The sender instead fell
673 ms behind real time and reached its ten-second timeout.

Across the capture the counters for lost or zero-filled active USB frames,
failed sends, controller flushes and stream recoveries stayed flat.
After the listener reported silence, controller completions continued at about
100 per second. The receiver buffer draining fits these observations. Its
instantaneous fill and the precise time it stopped rendering are unknown.
Pausing and resuming the player failed to recover sound. Reconnecting the
same AirPods restored audible stereo playback with Game Mode off.

The first unflashed recovery candidate checked the actual sent-frame deficit
on each fast restore packet. The variable-speed candidate retains this guard.
Four consecutive sends more than half the reported starting delay behind real
time end the unsuccessful refill and return to normal pacing. At the measured
average cadence, a replay stops after 525 ms. The host pipeline also exercises
that workload with a simulated 64 ms sink and checks continuous output after
the fallback. A new Off request or an eligible fresh USB stream can retry
with a new receiver report. A separate regression exercises a short PCM window
that used to wrap a 48-frame deficit to 4,294,967,248 queued frames and force
a stream restart. Hardware acceptance still requires a confirmed live Off
transition and continuous audible playback.

The first unflashed candidate also optimized the waveform search. The current
preview removes that search entirely. Its 32-bit PCM converter reuses the
same filter coefficients across output frames with the same fractional phase.

Algorithm background: [Verhelst and Roelands, WSOLA (1993)](https://sps.ewi.tudelft.nl/Education/courses/ee4c03/assignments/audio_lpc/roelands93icassp.pdf).
