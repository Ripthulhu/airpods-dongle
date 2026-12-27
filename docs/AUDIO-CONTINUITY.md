# USB playback and recovery

For a playback problem, start with [return and recovery](#usb-return-and-recovery)
and the [late-packet snapshot](#single-late-usb-packet). To inspect a host
format or test an encoder change, use [USB formats](#usb-formats) and
[transport checks](#transport-quality-checks). The [trace layout](#trace-protocol)
and [collector](#collection-and-controlled-comparisons) describe how to
separate USB input, encoder progress and radio submissions.

## USB return and recovery

Game Mode defaults to **60 ms**. The [CLI](CLI.md#game-mode-receiver-buffer)
can save 15, 30 or 60 ms on each dongle. On a phone handoff
or a Bluetooth restart after a USB pause, the Pico first restores normal
buffering at **150 ms**. The USB queue still targets 960 frames (20 ms)
during steady playback. A receiver report describes the delay at the time
of the reply. It cannot establish when a listener heard the audio.

On the first USB connection with Game Mode already requested, 0.1.77 could
go straight to 30 ms. With music already playing, an 11 ms estimate led to
just 9 ms of refill and sustained distortion. A manual switch to normal
buffering got a 14 ms estimate and added 136 ms. Playback stayed clean when
Game Mode was enabled again.

The updated startup path waits for the last silent packet to be accepted.
If the receiver target is still unknown, the Pico requests 150 ms on the
owned USB stream, fills the measured shortfall, then waits 500 ms before
requesting the selected target. The 11 ms regression case now schedules 6,672 frames
(139 ms). A USB pause during that refill requires a new measurement. A
live Game Mode toggle on a running stream still uses the direct transition.

The refill is bound to the USB playback generation. If USB closes and reopens
between policy polls, the old refill stops before it can read the new stream's
first samples; a fresh receiver measurement starts the next refill.

The Pico now counts accepted audio from the first warm packet through a
buffer request and its reply. A reply that leaves the clock at 10 ms keeps
this history. Actual clock adjustments, new USB or encoder generations,
control session replacement and ownership loss start a new measurement.
Steady normal playback retains only the last packet as an anchor. A pending
target cannot trigger the 30 ms guard until it is confirmed.

An unconfirmed 150 ms restore on the returning USB stream can get one more
write after two seconds. Each write needs its own fresh positive report.
Missing reports stay distinct from reports valued at zero. If both writes
received zero and the second timed out, the next steady packet can trigger
one verified Suspend/Start only if the independent sender deficit is still
over budget after catch-up. That decision expires 100 ms after the deadline.
A verified normal target or a new connection re-arms this fallback.

If the control queue is full, the sender retries a Game Mode switch at
most once per 10 ms audio frame for up to two seconds. A queue refusal
does not start the separate wait for a Bluetooth send or a receiver reply.
An expired USB recheck retires the relay's earlier confirmation and
disables the short radio flush timeout. If a low target reached the buds,
the dongle requests normal buffering. A mic opening or a pending release
can take the first available slot for that restore without extending its
deadline.

Cold USB startup also gets a single normal recheck. With fixed-pitch
packet pacing, a first zero received within 500 ms of an actual 150 ms
write allows one provisional 150 ms refill on a healthy, current USB sender.
The Bluetooth callback records the zero and leaves the decision to the
playback loop. It can wait within that same window for the first warm packet
in the matching encoder and control session. A sender already over budget
is ineligible. A USB refill keeps the normal timer until a complete packet
is due, even if the previous encode finishes during this decision.
A positive report supersedes this work. A
missing reply, duplicate zero or a zero on the recheck starts no extra
adjustment. A zero never confirms the target. iOS 26.1's pending-transition
handler appears to calculate the full shortfall for an explicit zero.
The scope checks, 500 ms guard and independent recheck are Pico policy.

The same recheck covers the intermediate normal write if the first Game
Mode request times out after a phone handoff or a retained USB restart.
A zero on the Game Mode write does not count as a zero on the normal write.
The returning USB stream rebuilds the measured shortfall
below 150 ms, even if the first report is already positive. An estimate
at or above 150 ms requires no drain. The normal refill finishes before
500 ms of steady playback and the next low target request. Turning Game
Mode off during this refill cancels the low request and lets the refill
finish. In a PC test, 13 ms on return and a subsequent 5 ms response to
Game Mode still sounded distorted. A full normal refill followed by the
same low target sounded clean. A report alone cannot verify playback.

An earlier PC trial requested 30 ms before the first silent packet.
On a distorted return the AirPods reported zero, then 13 ms on the 15 ms
request. Switching to 150 ms on that stream produced a 21 ms report and
a 129 ms refill that cleared the distortion. On these returns, 0.1.77 requests
30 ms only after the normal refill and settling period. If the last silent packet
waits for a send grant, the sender carries at most one packet of timing
debt into the first music packet. The running USB reserve stays at 20 ms.

On the 15 ms preview with the full refill, one PC pause and four phone
handoffs recovered automatically. The pause sounded clean. The listener
heard a brief glitch at the start of PC music after handoffs. With a 45 ms
gap between accepted packets in the USB timing test, the modeled 30 ms
receiver ran dry and the 60 ms receiver stayed fed. Both senders caught up
without restarting. The model cannot establish what a listener will hear.

USB packets can still arrive while the old sender waits for Suspend.
On admission of a new sender, reset pending USB loss along with sample
debt. Keep the retained onset, cumulative drop counts and normal detection
of new losses. A duplicate Start acknowledgement cannot retire new loss.

During a normal USB restart, a delayed silent packet can run up another
backlog before music starts. With the same valid stream and no new input
loss, the sender keeps up to 60 ms of that work and retires only the
excess. A grant still waiting during priming no longer counts as cancelled
just because the worker reached its recovery threshold.

Version 0.1.77 enables `AIRPODS_USB_ELD_RTP_RESTART` by default. A confirmed
AVDTP Suspend followed by Start on the retained USB AAC-ELD channel starts
RTP and Apple unit numbering at 1 with a fresh sample origin of 0.
A player pause that leaves Bluetooth streaming, a USB
endpoint edge alone, and an encoder reset alone all preserve numbering.
The host tests check both arrangements against the pinned Bluetooth stack.
The tests cannot predict how the AirPods will render either sequence.

If the USB endpoint stops while AAC-ELD keeps streaming, the Pico clears
the old PCM. On the first read after USB returns to that empty queue,
the explicit-feedback build extends the idle audio to rebuild the 960-frame
reserve. It measures the shortfall once, accounting for deadlines already
due. With on-time 1 ms USB packets this puts 20–29 ms of silence before
the first music sample in the outgoing units, depending on packet phase.
Previously the first few samples could play immediately and then be
interrupted by up to 9 ms of zero fill. The encoder continues on the same
10 ms schedule. A player that keeps sending silent USB packets through
the pause retains its existing reserve and gets no extra silence.

An exception applies when the AirPods are using Hearing Aid in Transparency
with amplification swipes enabled. Windows can send silent USB frames even
after a player pauses. For this combination the Pico requests AVDTP Suspend
after at least three seconds of digital silence on an owned USB AAC-ELD
stream. The connection stays open and the next nonzero sample can start
playback again. Even a signal below the usual AVRCP playing threshold
interrupts that silence window. A refusal on the running channel leaves
playback alone until audio resumes. A live microphone, call or phone
route prevents this optional suspension.

This gives the AirPods a playback stop to act on. Whether they redirect a
swipe to amplification depends on their own state. The Pico never translates
a Windows volume event into a fitting edit.

When a shared Pause and a peer Suspend arrive together, the Pico can
restart for a new PC microphone request once it has observed silence on
the same USB stream. The original owner, controls and media channel must
still match. A peer Suspend on its own still takes precedence.

## Low-latency continuity

The 0.1.76 preview addressed two sender behaviors exposed by the 15 ms
receiver target. A brief USB pause left AVDTP running but changed the silence tail to
two 10 ms access units per packet. Separately, repeated 12 ms submissions of
10 ms audio could accumulate a delivery deficit without crossing the existing
60 ms transport stall threshold. Turning Game Mode Off changed buffering but
did not establish a fresh decoder boundary. The reported stretched or repeated
audio is a hardware observation; its exact receiver-side mechanism is not
established by these software regressions.

The sender keeps one 480-frame access unit per packet while the low
target may still be active, including USB closure and relay handoff. Requesting
Off or sending the 150 ms command does not immediately lift that cap: a fresh
restore report must retire the low target first. The ordinary USB reserve stays
at 20 ms, and the broader transport recovery budget stays at 60 ms.

During steady, owned USB playback with the low target confirmed, elapsed time
between accepted packets accumulates against the audio duration actually
submitted. Retained PCM sent faster than real time repays the deficit. The
0.1.77 firmware allows a deficit above 30 ms another 30 ms to catch up. If the
deficit is still falling at that deadline, the sender allows up to one more
10 ms packet interval. This deadline stays fixed. A flat or growing deficit
after the initial window, or a deficit still above budget at 40 ms, triggers
the existing confirmed Suspend/Start recovery. The check excludes priming,
microphone use and finite target adjustments. Turning
Game Mode Off does not erase an already-latched recovery decision. A target
change and its bounded refill are distinct from a confirmed transport restart.

No inferred RTP skips are introduced. Accepted packets and Apple access units
retain their normal numbering, refused sends retain their identity, and media
timestamps survive encoder resets on the same media channel. Host regressions
cover all three Game Mode targets, fixed-PCM pacing, explicit USB feedback,
short-jitter catch-up and 60/150 ms receiver controls. The pinned SDK tests also
exercise serialized RTP headers through the new pause and timing cases.

See the [0.1.76 investigation](archive/2026-12-10-low-latency-continuity.md) for
the failing-before evidence and validation details, and
[AAC-ELD protocol notes](../aac-eld-apple.md#low-latency-continuity) for the
wire continuity contract. Hardware acceptance remains open: Bluetooth stack
acceptance and successful restart signaling do not prove radio delivery,
receiver buffer occupancy or audible recovery.

## Buffering and scheduling

At 48 kHz, ELD encodes 480-frame units. USB startup retains at most 1,440 frames.
During playback, clock adaptation targets 960 remaining frames (20 ms) after a
read. The base high-water mark is 3,840 frames. A running ELD stream can retain
one extra unit during a burst. With Game Mode off, the microphone closed and
150 ms receiver buffering confirmed, it can retain a second unit (4,800 frames
total) while the most recent accepted send is under 80 ms old and the stream
has earned trim credit. The ordinary USB trim allowance still requires a
send within 40 ms. Fallback codecs extend the base high-water mark when
four codec units exceed 2,880 frames.

With explicit feedback, automatic refills after USB startup or a Game Mode
return can spend only the frames left after the sender pays for its
current read, outstanding audio and 960 frames of reserve. The sender
converts the remaining 9 ms
clock balance back to normal speed, including its fractional part, and
accounts for time since the last timer tick. If another accelerated read
would dip into that reserve, normal pacing resumes. Explicit Off still
uses the measured refill with overlap when needed.

On the same normal route with a reported delay of at least 90 ms, USB
can cross 4,800 or 5,280 frames just before the timer accounts for the
next packet. Before trimming, ingress includes the elapsed part of one
10 ms tick in its queue check, whether a Bluetooth grant is pending or
just arrived. It never advances the encoder deadline or clears a loss.

If the timer and worker are both late and no packet is being prepared,
USB can reach that boundary before the ninth unit is booked. From 60 ms
to just under 80 ms since the last send, ingress can count elapsed time
through the ninth unit (3,840 to 4,320 frames due). At exactly eight units
the USB clock may already be a few samples ahead. The timer still owns the
actual count. The worker rechecks that count before encoding. Both checks
require the same session, owner and USB revision as the previous encode,
no drops, normal clock coverage and a plausible delay report covering the
debt plus one more 10 ms unit. For example, 81 ms due needs at least 91 ms
reported. The report can be old, so it only gates this allowance. It
cannot tell us the current receiver queue depth.

An encode prepared before the 80 ms boundary can still be waiting to
run when the next USB frame arrives. The worker has already charged the
audio unit, but the outgoing packet can still be empty. On this route,
ingress keeps the pending-packet allowance for a prepared, running or
completed job from the current session until publication or the grant cutoff.
This keeps a 4 ms encode that finishes at the boundary from discarding
192 queued frames. The 20 ms reserve and the worker deadline stay the same.

On that normal USB route a late grant can leave more than 3,840 frames
due even though the FIFO still holds all of them plus the reserve. With
a reported delay of at least 90 ms the worker can enter catch-up through
4,320 due frames. The reserve target remains 960 frames. All three checks
(before encoding, while waiting for a grant and after sending) allow the
usual 120-frame clock tolerance, so 840 frames must remain after covering
every due frame. The larger allowance of 5,280 due frames for 40 ms
requires a send in the last 10 ms or a pending grant with both the packet
and last send under 90 ms old.

If the main loop holds the Bluetooth lock across the 90 ms boundary,
it releases the lock once to dispatch pending callbacks before deciding
how to recover. This applies only to a current, fully buffered USB
packet that is itself under 90 ms old. The worker immediately checks
the resulting state. A USB interrupt at the boundary retains the existing
queue allowance for that one USB frame so it cannot discard samples
before the check. The worker still decides at 90 ms whether it can keep
all the queued PCM.

After 40 ms, a successful send less than 2 ms old can earn one more encode.
The same USB stream must still own playback, with no pending packet or new
loss. The delay report must cover the backlog, any elapsed time missing
from the last timer tick and one more 10 ms packet. Further sends must
arrive less than 10 ms apart. At 60 ms, an already progressing sender
gets up to two more packet periods only if the backlog including elapsed
time is within 240 frames of the ordinary 3,840-frame limit. Each such
encode must be among the first four earned since the 40 ms mark.
Catch-up ends at 80 ms. The backlog must fall to 2,880 frames or less before
the same encoder can try again. Small losses already counted at ingress
spend existing trim credit. The reported delay is a previous receiver
measurement, so the actual amount of playable audio can differ.

The send grant for that extra packet can arrive on a later loop pass.
The packet has already consumed its PCM, so the receiver margin must
cover it as well as the next packet. Waiting for the grant cannot extend
either deadline. A microsecond timestamp of zero is valid when the clock
wraps. The sender tracks whether a send occurred separately from its time.

In the audio trace, `usb_grant_poll` records the ages of the last send and
the queued packet before releasing the lock. It does not prove a grant
was waiting. `usb_drain_finish` marks an extra encode earned after 60 ms.
`usb_drain_stop` marks a lossless normal-buffer backlog that still required
recovery. Both give elapsed catch-up time and the difference between the
latest submission and the last grant used for an extension. A zero
difference means the same send. A missing difference means no grant
had earned an extension.

### Recovering on the same USB stream

When a Bluetooth send grant stalls beyond normal catch-up, the Pico can
make one attempt to keep the stream open. This applies to steady USB
AAC-ELD playback with Game Mode off, no microphone activity and a normal
150 ms receiver target. The waiting packet must still belong to the
current stream and be within its send budget.

The sender keeps the encoded packet and trims the oldest unencoded audio
to leave 1,920 PCM frames. It schedules 960 of those frames for playback
and keeps 960 in reserve (20 ms at 48 kHz). The encoder, RTP sequence,
audio unit numbers and media clock continue on the same channel. The
sender blends both channels across the cut for 2 ms. The trim
can still cause an audible skip, and any audio already discarded
by the controller is lost.

While the original grant is outstanding, the same packet can accumulate
up to 3,840 frames of work above the reserve. The USB interrupt and sender
use the same limit, including while the stack is submitting that packet.
An explicit refusal ends this extra allowance. Neither the trim nor a retry resets the original 150 ms
deadline. At 48 kHz, the observed 3,216 frames of work plus 960 in reserve
now fit. The replay accepts a grant at 149 ms and takes the fallback at
150 ms, even if the callback runs before the worker.

At least five packets must go out and the backlog must fall to two units
or less within 900 ms. The Pico then requests a fresh measurement at
150 ms and refills the measured shortfall. The entire attempt has an
eight-second limit including the control response windows. A successful
repair starts a five-second cooldown on that stream.
If the positive reading that sized the refill was below 90 ms, the Pico
asks for another reading after 500 ms of settling. If the control queue
is busy, it checks again every 50 ms for up to two seconds from the
start of settling. It queues at most one request on the same active route
and yields to new delay reports, explicit mode changes or mic use.
This check schedules no new refill. A missing or
still-low reply keeps the shorter limits for the next radio stall.
If the attempt fails on that stream, the fallback is the existing
Suspend/Start restart. A change of owner or route cancels the attempt.

### Opening and closing the USB mic

The microphone needs a fresh normal-buffer reply. If Suspend interrupts
that request, the next stream must measure again. While its first packets
go out, the normal send deadline remains 150 ms. A low target already sent
to the AirPods keeps the stricter 60 ms deadline until normal buffering is
confirmed. A cleared measurement never gives packets a zero deadline.

The `r` diagnostic's `HANDOFF` row separates Windows capture requests
(`usb_mic_edges` counts both opens and closes, `usb_mic` gives the current
state) from the last AirPods mic Start (`mic_start_ms`). `preparing` means
the mic is waiting for playback, `running` means the uplink started, and
`failed` indicates a failed capture attempt. Use the mic timing counters
to check that audio packets actually arrived.

Changing the mic request retires old timing history. A prepared USB
AAC-ELD music packet can still use its grant if the same source, encoder
and channel remain current and the packet is within its send budget.
Discarding it would lose 480 frames of already-consumed music even when
the USB drop counter stays at zero.

If capture closes while the first frame of a duplex pair is waiting for
its partner, the worker can send it alone. The frame must be under 12 ms
old on the normal 150 ms USB route with the same owner, session and USB
output. A replacement route cannot inherit it.

If a full capture queue stops accepting mic samples, the 150 ms mic
freshness check can expire while stereo audio is queued. A frame already
admitted under the duplex allowance can drain within the original 40 ms
send window on the same stream and capture request. This allowance earns
no new catch-up work and ends when the backlog drops.

When stereo is behind during USB capture, the encoder can finish one
already-due second frame in a held packet before the general control pass.
It releases the Bluetooth lock during encoding. This requires the normal
150 ms receiver setting, a current stream and a first frame under 12 ms
old. No second frame is taken from future audio. If the queue is already
at the recovery limit, an earned catch-up attempt can finish the pair
only with intact source audio and a recent successful send.

The mic checks the current capture request again at the send grant. A
rapid close and reopen cannot start an obsolete request. Repeated close
events preserve the original Stop and its timeout retry. After the uplink
goes quiet, a delay on the last silent packet carries at most one packet
of timing debt into music, even while the mic finishes its cleanup.

Once the uplink is quiet, the dongle cancels any unsent Stop retry before
reopening capture. If the decoder resets after Start has been queued, the
mic gets up to one second to become ready. A failed reset or cancelled
Start lets the next control command proceed without disconnecting the buds.

If the AirPods reject a playback restart after a USB mic session closes,
the dongle yields the shared route. It can ask for control once more when
fresh PC music, four seconds of idle reports from the paired buds and a
fresh local idle reply agree. A new capture, phone activity or explicit
denial cancels that attempt. The dongle never forces a phone handoff as
part of this check.

### Measuring long Bluetooth grant waits

The .0076 study builds keep the same USB reserve, receiver settings and scan
policy. Set `AIRPODS_RADIO_STUDY=ON` for the control. For the other build also
set `AIRPODS_TEST_USB_A2DP_PRIORITY=ON`. Both options default to OFF. The
second build extends the [A2DP priority request](GAME-TRANSITION.md#game-mode-and-a2dp-scheduling-priority)
to eligible ordinary USB AAC-ELD playback. The microphone, phone and ownership
checks still apply. A command acknowledgement alone cannot tell us how the
radio allocated airtime.

Run `python tools/audio_diagnostics.py --radio-study` after a skip. The
USB-only selector (11, 5) reads the last seven waits of at least 20 ms
observed by the foreground loop, oldest first. This includes some waits which
recover without an audible skip. Records survive a link change until replaced
or the Pico reboots. Reading does not clear them. The 8-byte header contains
version 1, record size 64, count, comparison flag and a little-endian 32-bit
serial. The newest record can change without advancing the serial until a
positive completion or link closure. Match the wrapped trigger time against
`--incident` and the link epoch. The study captures counts and timing only.

The transport observes the existing shared ring index reads, HCI reads and
writes. It sends no diagnostic traffic to the radio. Counters start at the
previous positive completion on the selected link, or at link binding if
there is no baseline. They include work before the trigger. The first
positive completion is timed before BTstack can reuse a slot. The final
poll is counted, but its completion event is excluded from other RX.
The short counters saturate at 65,535. Interpret observations within a
single continuous playback stretch. A long pause can span the 32-bit
microsecond timer wrap. In particular:

- A long poll gap or old last poll points to delayed host service. Check
  for receive backlog, invalid cursors or read errors before drawing a
  conclusion. Null backlog means no current sample since a cursor changed.
- A persistent outbound backlog with regular polls and little consumption
  points to the radio input path. Consumption is counted for the entire
  shared bus. It does not show which ACL packets reached the air.
- If the outbound queue drains, regular reads return other events or
  AirPods data and the eight slots stay occupied, the wait is downstream
  of the shared bus. Compare per-link flushes including the following
  restart stages. A completion alone cannot distinguish delivery and discard.
- Scan state comes from a matching successful controller reply. The scan
  window can end or be deferred after the trigger. Unknown priority means
  no confirmed command for this link. Mode comes from BTstack, and interval
  zero means no nonzero Mode Change interval was observed for this link.

#### Following the first return after a stall

Use the ordinary-priority study build first. The normal firmware has no
study recorder. Use a new filename for each connection.

```sh
python tools/radio_timing.py --seconds 180 --credits --output returns.jsonl
python tools/analyze_radio_timing.py returns.jsonl
```

`--credits` polls timing at a target interval of 157 ms. It reads detailed
USB history at the first poll, on new gaps and while a window is open.
Otherwise it refreshes that history at the first poll after 523 ms to
catch changes in QoS. It sends no Bluetooth commands. Add `--clocks` only for an
intentional clock comparison. The default 523 ms collector and selectors
5–7 still work on older study firmware. USB access has a cost, so compare
against a passive run without the faster collector before attributing a
difference to the radio. The lab builds compute LHDC reciprocal gains with
the RP2350 FPU to fit the recorder without reducing the codec heap reserve.

The firmware keeps the last uninterrupted gap of at least 90 ms in a
dedicated slot and three other gaps of at least 40 ms. A gap measures time
between positive HCI packet completion events for the AirPods link. The
recorder saves the report ending the gap and up to three subsequent
positive reports, including sub-millisecond returns. A new qualifying gap,
an interruption or the fourth report closes the window. No reports are
invented for a wait that never ends. Selector 5 covers those waits. This
history starts over when the ACL is rebound, including handle reuse.

The analyzer merges repeated and partial reads by epoch and gap serial.
The CDC timing report shows the requested passive scan window in
`[BLE] window_units` (0.625 ms each). Values 12, 48 and 80 indicate
playback, idle and automatic return. Zero means scanning was stopped.
The timing snapshots only confirm the controller's scan enable state.
Keep recordings of different builds separate and exclude profile transitions.

For each scan state, `direct_80ms`, `direct_125ms` and `direct_300ms`
count consecutive gap ends within 10 ms of one period. With at least five
gaps, `end_phase_strength` measures how tightly the ends cluster when
folded over each period on the Pico clock. Values near one can come from
events many periods apart. Compare like durations of active playback and
check `excess_over_40ms_us` alongside the count. It sums only the part of
each credit gap above 40 ms. None of these metrics measures audible loss.

Read `credit_history.counts` for busy requests, link changes, skipped
unchanged reads and missed records since the first read. The dongle clock
gives the largest interval between detail snapshots (`max_read_interval_us`)
and the largest delay from timing to detail in a poll (`max_snapshot_lag_us`).
Historical slots at the first read can
predate collection. A device timeout on a passive timing read breaks
continuity. A timeout on the optional detail read preserves that timing
sample. The analyzer counts these separately under `device_timeout` in
the main and credit history counts. Check `severe` for raw follow-up delays, credit counts,
flushes, queue depths and outstanding packets before BTstack consumes
each event. The JSONL retains the original timestamps and both cursors.
Join a window to the main gap history by epoch and serial, never by USB
read number. The two snapshots are taken at different times.

A positive return after a pause establishes a new baseline even if it
came in under 40 ms. The next long gap still splits the clock fit. Its
detail window is eligible if the gap itself was uninterrupted.
BTstack can count one pending packet as outstanding before the transport
commits it. Compare `outstanding_before` with `acl_submitted` separately.
More credits than outstanding packets gives `credit_underflow`, which
excludes that window from the two queue patterns below.

`credit_history.accounting` reconstructs the number of successful ACL writes
still awaiting credit. The first report can include zero or one pending
write. Subtract each credit and add the next interval's writes. At every
step the result must cover the returned credits and be within one of the
stack count. A pending packet cannot vanish without a write. Only use
complete, single-handle windows with matching timing records, ordered
timestamps and no interruption, probe, flush or transport error.

`eight_reserved` lists resolved windows that started with eight outstanding
packets. Check `uncredited_writes[0]` and `pending[0]` before calling this
eight writes. `eight_written_us` measures from the last successful write to
that first return when all eight were written. The effective capacity can
be smaller than eight. Use selector 5 for actual send waits and capacity.
Neither measure tells when a packet went over the air.

For four single-handle reports of two credits each, the simple examples
below assume no other traffic between reads.

| Pre-read bytes | Controller writer | Interpretation |
|---|---|---|
| 48, 36, 24, 12 | Fixed | All four events were already visible to the host on its first read |
| 12, 12, 12, 12 | Advances by 12 each time | One event visible at each read. A backlog inside the controller is still possible |

These are ring observations. Even the second sequence may be a rapid
burst if an internal queue drains on successive host interrupts. Look at
the actual time differences. A completion can include discarded packets.
A flush notification by itself does not count how many packets were freed.
The analyzer separates incomplete windows, bad samples, mixed traffic and
other credit counts. It cannot infer RF delivery, audibility or root cause.

Selector (11, 8) is USB-only and read-only. The response is little-endian
and at most 500 bytes. [The decoder](../tools/radio_returns.py) describes
the exact field order.

| Section | Bytes | Contents |
|---|---:|---|
| Header | 20 | Version 1, window width 104, window and negotiation counts, link epoch, snapshot time, newest gap and negotiation serials |
| Each window | 104 | Gap serial, end, duration, AFH map age, report count, channel count, scan, priority, role, close reason, four handle counts and four report slots |
| Each report slot | 20 | First and last successful ACL write times, delta, ring reader and writer, returned credits, outstanding packets, successful writes, flags, flush count and packet boundary mask |
| Each negotiation | 32 | Event time, rate, bucket, latency, last corresponding host and priority request times, event, status, role, service, direction, observed host mask, outstanding host mask and HCI flags |

Times are low 32 bits of microsecond uptime. For the first report use
the 32-bit gap duration. Later deltas are 16-bit microseconds below 40,000.
Cursor offsets wrap at 4,096 and are sampled before reading the four-byte
transport header. Write times are sampled just after successful submission.
Counts in bytes saturate at 255. Boundary mask bit N means PB=N appeared.
Report flag bits 0–5 indicate an interruption or error, probe overlap, no
valid cursor sample, missing link, incoming ACL data and other incoming
traffic. AFH count zero means disabled, 255 unknown. Age 65,535 ms means
unknown or saturated. A cached map can lag scheduler state.

The two most recent Flow Specification Complete (0x21) and QoS Setup
Complete (0x0d) events share a separate history. Host mask bits 0–2 mark
observed QoS Setup, Flow Specification and A2DP priority commands. Only
the first two have pending bits. Command Status rejection clears the
corresponding bit. Matching events on the bound link clear it after
recording. Treat this as overlap evidence. Commands before binding,
missing replies and concurrent peer requests can obscure attribution.
Failed outcomes have no usable numerical result. Look for a 3,750 µs
interval preceding a longer one, since a temporary activity can restore a
previous interval. Access latency does not measure a packet outage.

#### Separating scan activity from retransmissions

Start with passive collection on a .0076 study build supporting selector 9.
Keep ordinary PC media playing, Game Mode off and the mic idle. Compare
equal periods of steady playback, then examine pauses and resumes separately.

```sh
python tools/radio_timing.py --seconds 150 --events --credits --output activity.jsonl
python tools/audio_diagnostics.py --radio-study --output waits.json
python tools/analyze_radio_timing.py activity.jsonl --waits waits.json
```

The optional `--waits` file is a single snapshot from the same boot and
playback run. `send_waits` matches the link epoch, first return time, gap
duration, transmitted and returned packet counts, bytes consumed and
maximum polling gap. Unmatched, incomplete or ambiguous records stay
separate. `wait_estimate_us` combines the millisecond count at the trigger
with the subsequent time to the credit. If present, `retry_interval_index`
is a zero-based index into the wider sampling interval.

`radio_service` counts newly observed gaps by command type and keeps details
for gaps of at least 90 ms and scan stops. Each age runs backwards from the
credit that ended the gap. A stop age of 4,100 µs and a successful reply
age of 3,500 µs place the reply 600 µs after the write. A missing reply
can fall in a different interval. Repeated markers retain the last time
only. Advertising counts are legacy LE report events, capped at 255.
Receipt of a report does not establish how long the scanner held the radio.
No advertising payload, address or audio is recorded.

Use a separate recording to read the controller's cumulative Classic TX
retry count. This option includes the passive event markers automatically.

```sh
python tools/radio_timing.py --seconds 150 --retries --credits --output retries.jsonl
python tools/analyze_radio_timing.py retries.jsonl
```

Both `--retries` and `--detail` request the .0076 vendor command 0xFCED with the selected
Classic handle and detail 1. The host waits two seconds for steady central
playback and spaces requests by 2.5–3.5 seconds. The dongle checks for
available ACL slots and command capacity, defers during a recorded wait
and expires requests after one second. A failed sample stops further
requests for that capture. A missing reply blocks another command of this
kind until it drains or the controller resets. Clock sampling is separate.

`retry_history.intervals` reports link-wide increments between two fresh
readings. A decrease discards the interval. `covered_gaps` lists whole,
unflagged credit gaps between the previous reply and the next request.
The controller can sample at any point during either request. A positive
delta can include control traffic or unrelated packets. A flat count can
also mean there was no transmit opportunity. Compare the passive run
before drawing conclusions.

Selectors (11, 9) and (11, 10) return the 48-byte timing header, up to nine
28-byte gaps, one 16-byte service record per gap and a 28-byte sample.
Only 10 may queue a new request. The 472-byte maximum fits one USB response.
The service record contains three little-endian 32-bit timestamps for the
stop, reply and last advertising event, followed by command mask, advertising
count, stop status and flags. The sample contains version, state, error,
acceptance on this read, then six little-endian 32-bit values for sequence,
request time, reply time, retry total and both gap serials. The original
14-gap format and credit history remain available on selectors 6–8.

#### Comparing link retries with controller traffic

On a .0076 study build with selectors 11 and 12, use the same track and
playback settings for both runs. Change one condition between recordings.

```sh
python tools/radio_timing.py --seconds 180 --detail --credits --output detail.jsonl
python tools/audio_diagnostics.py --radio-study --output waits.json
python tools/analyze_radio_timing.py detail.jsonl --waits waits.json
```

Selector (11, 11) is passive. Selector (11, 12) can queue 0xFCED followed
by 0xFDCE mode 1. Both commands share a one-second deadline. A newly
observed send wait can bring the next sample forward, subject to a
two-second cooldown. Each command waits for controller capacity. A
failed command or uncertain active USB timeout ends active collection
for that run. Use `--events` alone with `--credits` as a passive control.

Both selectors keep up to seven gap and service pairs and append a
112-byte version 1 extension to the retry sample (188–496 bytes total).
It includes separate command times and sequence boundaries, the 0xFCED
ratio and raw receive score, 32 little-endian 16-bit words from 0xFDCE,
the cached channel map with its age, and the send-wait serial. A missing
or stale map cannot establish which channels were in use at a stall.

`detail_history` distinguishes the selected link's retry count and receive
score from the controller-wide packet histogram. The score is a smoothed
indicator, not a packet loss percentage. Words 0 and 1 count received NULL
and POLL packets. Words 10–19 are shared transmit bins. Words 22 and 23
form a 32-bit staged byte count, which can increase before transmission.
Use adjacent samples from one epoch and check the bounds on both time
intervals. A reset close to counter rollover may resemble a valid wrap.
Only whole gaps covered by both reads belong in the joint comparison.
These counters alone cannot distinguish interference from a missed
receive opportunity at the peer.

#### Inspecting the channel survey

The .0076 study build has a USB-only channel snapshot. Use a separate run
from clock, retry and packet probes. Leave Game Mode and the mic off.

```sh
python tools/radio_timing.py --seconds 180 --channel-groups --credits --output channels.jsonl
python tools/analyze_radio_timing.py channels.jsonl
```

The collector alternates between receive weights (selector 14) and survey
values, marks and holds (selector 15). Each successful response has its
own timestamp and classification pass. Each group uses seven backplane
reads and returns 273 bytes. Keep the two samples separate, even when
their pass numbers match. The older `--channels` option requests all six
arrays together (selector 13, 510 bytes). It uses eleven reads and may
exceed the time budget during playback.

The firmware checks for an active, awake link, a credit in the last 5 ms, three free slots and
no other pending measurement or recovery window. Only an explicit request
can start a read. The firmware spaces admitted attempts at least three
seconds apart. The collector times its next request from completion,
retries a busy group and switches groups only after a valid snapshot.
It stops requesting snapshots after a bus error, timeout, invalid
weights or a read taking 500 µs or more. The firmware checks elapsed time
between transfers and flags the affected credit interval as probe overlap.
One slow bus operation can exceed that target. Compare with a passive run.

Each list in `channel_snapshot` is indexed by Classic channel 0–78.
`survey_raw` contains signed controller values with no calibrated units.
`mark` and `hold` track survey exclusions. `rx_g` is weighted by received
packet type. `rx_b` includes invalid headers and several other RX statuses.
`rx_m` counts a gated status only. All three are controller-wide classifier
inputs. They can saturate or reset, even between identical readings.
They cannot count outgoing attempts or identify a negative acknowledgment.
Use `channel_history` to compare each reading with its cached map and age.
The gap serial is the latest observed at sampling time. A snapshot can
postdate a wait by seconds and cannot establish the channel used for a
specific packet. A changing classification pass discards the sample.
Individual bins can still change while the host reads them.

#### Comparing the two radio clocks

The same study build also has a passive USB timing history. For a live
comparison, start the collector during USB playback with the microphone
idle. Use distinct filenames for each run.

```sh
python tools/radio_timing.py --seconds 120 --output passive.jsonl
python tools/radio_timing.py --seconds 600 --clocks --output clocks.jsonl
python tools/analyze_radio_timing.py clocks.jsonl
```

Selector (11, 6) returns the last 14 gaps of at least 40 ms between positive
credit returns on the selected link. This includes non-media traffic.
Selector (11, 7) also asks for one clock sample. Only the explicit
`--clocks` option uses it. During active central-role USB playback the Pico
reads its controller's native clock, then requests the peer's clock offset.
The offset request adds traffic on the link. The host varies the wait
between requests by up to 1.6 seconds above a 37.3 second minimum so USB
polls cannot repeatedly select just one phase of the 80 ms cycle. Firmware
limits attempts to one per 35 seconds and cancels on route changes.
Both clock commands defer during a recorded grant wait, with the original
one-second deadline. A usable clock sample starts with state 1 on an
explicit request and ends with state 6 in the same run. A cached state 6
alone cannot establish freshness. State 7 means failure.

The analyzer splits the capture on inactive or missing reads, link and
priority changes, and lost history. It groups known LE scan states separately
and excludes probe overlaps, interrupted intervals, missing outgoing ACL
traffic, bad cursor samples and transport errors. Probe overlap counts
and the longest overlap remain visible even when excluded from scoring.
An interrupted interval also starts a new fit. The peer estimate adds
1.25 ms times the offset to the native clock at 312.5 µs per tick. Allow the
native half-window, tick quantization and about 1.25 ms offset uncertainty.
See [Bluetooth HCI §§7.1.24, 7.5.6 and 7.7.28](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-62/out/en/host-controller-interface/host-controller-interface-functional-specification.html).

For each clock, the first 30 bracketed 40–55 ms gap midpoints set an 80 ms
phase. Compare later hits within 10 ms and check direct 70–90 ms neighbors
inside clock coverage. A 1.28 s schedule can also appear aligned at 80 ms.
`short_bursts` counts only the first short gap in each cluster of gap ends
at most 90 ms apart. A cluster used to fit the phase cannot vote again.
`short_bursts.direct_pairs` separately counts the first consecutive pair
of short gaps in each later cluster with ends 70–90 ms apart. Both must
favor the same clock after timing uncertainty. A missing or filtered
record breaks adjacency.

Read `limit` first. The comparison needs at least five training clusters.
The first-gap and direct-pair counts must each give the same clock a net
advantage of five clear votes in later clusters. A single early cluster
cannot establish recurrence. These checks screen out weak comparisons
without establishing statistical significance. The peer estimate tracks a
native-clock candidate. An internal snoop link can use another offset,
so agreement with the central clock cannot rule out earbud scheduling.
The modulo arithmetic here applies specifically to the 80 ms comparison.

A constant clock offset
rotates the phase equally for every gap. If drift is small, compare
`first_aligned_ends` across a reconnect with a different offset and the
same Pico boot. A pattern following the central clock can still be produced
by an earbud following the link schedule. A credit gap alone never identifies
an audible dropout or warrants a restart.

### Larger stalls and format changes

On USB close and reopen, the SBC fallback discards any unsent frames from
the old source, including a partial packet or a refused send. A retry in
the same stream keeps its original packet. Accepted packets keep their
place on the Bluetooth media timeline.

Larger stalls reconcile PCM loss and elapsed sample debt in one counted
recovery. Lost source time beyond the trim allowance triggers the existing
confirmed Suspend/Start path. Both codec state and media clocks reset at the confirmed
boundary. Failed Suspend, rejection or a missing Start confirmation falls back
to disconnect and saved-pair reconnect. This recovery path still needs hardware
verification; the exact receiver-side failure mechanism is unproven. An ownership
or input change keeps an already queued Suspend and its original deadline until
its acknowledgement. If that acknowledgement never arrives, the Pico closes
the uncertain transport before starting another stream.

Timer and send callbacks schedule work. The main-loop worker encodes at most
one ELD unit per pass. Absolute timer deadlines and fractional sample debt are
retained. The established RTP sample clock and AAC-ELD headers are unchanged.

Normal USB clock correction uses a 320 ms occupancy average and +/-64 Q16 steps
(approximately +/-977 ppm), with a 120-frame dead band. It freezes during
backpressure and Game Mode's finite 0.9/1.1 adjustment. Phase and filter history
survive block/rate boundaries. Changing rates first accrues elapsed time and
converts the existing sample debt into the new rate domain instead of clearing
it. An integration test with jitter and repeated live changes reproduced source
loss before this correction and completes without that discontinuity afterwards.
The explicit USB feedback requests the same small host rate correction once
the filtered reserve moves more than 24 frames from 960. The internal 120-frame
clock dead band and 840-frame catch-up floor stay separate. Host tests cover a
32 ms delayed response and steady clock drift; live Windows packet timing still
needs checking.
A 33-tap, 128-phase windowed-sinc filter adds 16
frames of delay (0.33 ms); its lower-bandwidth table applies during 1.1 source
consumption. Regenerate coefficients with `python3 tools/make_resampler.py`.
The worker copies its bounded source window while excluding USB IRQs and performs
filtering afterwards with interrupts enabled.

## USB formats

The release advertises the following USB Audio Class 2 alternatives.
The host selects one playback format at a time. Alternative 0 is idle.

| Interface | Alternative | Format | Maximum per 1 ms frame |
| --- | --- | --- | --- |
| Speaker 1 | 1 | 48 kHz stereo signed 16-bit | 196 bytes |
| Speaker 1 | 2 | 48 kHz stereo IEEE float32 | 392 bytes |
| Speaker 1 | 3 | 48 kHz stereo signed 32-bit | 392 bytes |
| Microphone 2 | 1 | 64 kHz mono signed 16-bit | 130 bytes |

All three playback formats use [asynchronous USB playback](GAME-TRANSITION.md#asynchronous-usb-playback)
with explicit feedback. Check the actual USB alternative in diagnostics.
The host mixer format alone cannot tell you what reached the wire.
[Codec precision](../aac-eld-apple.md#encoder-bandwidth-and-precision)
describes the separate boundary between the PCM ring and encoder.
Changing formats clears obsolete samples and resets the USB clock state.

### Transport quality checks

A quiet eight-second Windows reference on 0.1.53 float r2 preserved all 384000 stereo
frames (768000 float samples) bit for bit in captured USB OUT request payloads
paired with successful completions. Both channels had unity amplitude and zero
sample error, including the sub-S16-level section and the 19/21 kHz test tones.
This is host USB driver evidence, not a physical-bus analyzer or an encoder-output
measurement. Two failed transfers occurred after the complete reference window;
the whole capture is not labeled error-free. Evidence: `pc02-quality.json` and
`pc02-stop-tail-validation.json` in the `usb-pcm-quality-20261029` artifact set.

For repeatable quality checks:

1. Use known, quiet 48 kHz stereo material with a unique alignment marker,
   separate channels, low-level samples off the S16 grid and high-frequency tones.
   Pause other audio sources; do not compensate for gain by changing live volume.
2. Record the selected USB alternative and its format. Filter capture to the
   intended audio OUT endpoint and match submissions with successful completions,
   including per-packet status. A float source or mixer format alone is insufficient.
3. Align the complete reference and compare sample bits, channel order, gain,
   nonfinite/clipped samples and frequency components. Keep transfer errors and
   their positions; do not hide an error by concatenating around missing audio.
4. If firmware configuration is observed separately, identify the exact build and
   report that as a separate observation. Record effective encoder bitrate,
   bandwidth, SBR and afterburner, not just requested settings.
5. Stop bounded collectors afterward. Retain inconclusive captures as such rather
   than treating absent packets or a mixed reference as a successful comparison.

The PC result establishes preservation only within that quiet reference window.
It does not establish full-scale clipping behavior, prepared encoder PCM,
decoded AAC fidelity, acoustic response, or long-run continuity. In 0.1.53, float
was rounded to S16 before encoding; a separate runtime snapshot confirmed a
16000 Hz AAC bandwidth at 255200 bits/s CBR. These were distinct downstream limits;
see [AAC-ELD bandwidth and precision](../aac-eld-apple.md#encoder-bandwidth-and-precision).

## Trace protocol

Report-3 typed feature 11 without a selector returns exactly 512 bytes. All integers are little-endian.
It does not reset counters, drain event history or alter playback. Features 5
and 9 retain their existing layouts. The response fits the existing 512-byte RPC
storage and uses normal 42-byte paging; command 10 remains the settings lease.

| Offset | Contents |
| --- | --- |
| 0, 1, 2, 3 | Version 1, event size 16, event count, flags. Bit 0 of byte 3 reserves the final slot for the latest hard USB restart decision. Bit 1 reserves two additional slots for automatic USB restart progress. Earlier firmware sets byte 3 to zero. |
| 4..27 | Six u32: snapshot microseconds, event serial, PCM used, sample debt, Game phase, RTP timestamp |
| 28 | Bit 7 indicates USB recovery diagnostics are available. Bits 0, 1 and 2 record the conditions at the last hard USB timeline recovery: actual USB PCM loss, deadline debt above the active hard limit, and stale send, respectively. Multiple bits can be set. |
| 29..31 | One counter per condition in the same order, each modulo 256 since boot. These counts survive event history rollover. Older firmware returns zero for bytes 28..31. |
| 32..127 | Twenty-four u32 statistics below |
| 128..463 | Up to 21 chronological events, each with u32 microseconds, kind, argument A and argument B |
| 464..495 | With flag bit 1 set, the latest automatic USB restart. Otherwise two more chronological events fit here. |
| 496..511 | With flag bit 0 set, the last hard USB restart decision. Otherwise this space can hold a 24th chronological event. |

The decision is captured under the PCM lock immediately before the restart trims
the FIFO. It survives event rollover and ordinary reads. A later hard USB restart
replaces it. A zero reason mask at byte 28 means there has been no such restart
since boot. Relay recoveries leave it in place.

| Offset | Decision data |
| --- | --- |
| 496..499 | Pico decision timestamp in µs, wrapping at u32 |
| 500..507 | Four little-endian u16 frame counts in order: retained PCM, due samples, input already discarded, earned trim credit. A value of 65,535 is saturated. |
| 508, 509 | Age of last accepted local submit and age of the oldest AU in the currently buffered packet, from its encode-job start. Each is in whole ms, capped at 254. A value of 255 means no timestamp. |
| 510 | Packet state: 0 empty, 1 prepared, 2 awaiting send grant, 3 awaiting explicit retry |
| 511 | Game Mode phase in the low six bits, requested at bit 6, local packet pacing adjustment pending or running at bit 7 |

Statistics, in order: USB packets; USB frames; maximum USB arrival gap in us;
bad USB packets; short USB reads; startup discarded frames; active discarded
frames; startup zero-fill; active zero-fill; maximum timer lateness in us;
maximum encoder time in us; maximum send wait in us; maximum send gap in us;
maximum packet age in us; controller flushes; controller completed packets;
discarded sample debt; local timeline recoveries; minimum PCM used; maximum PCM
used; clock rate Q16; requested BLE scanning; selected USB alternate; maximum
full PCM-read/filter/encode unit time in us. The minimum is `FFFFFFFF` until a
normal USB resampled read. Controller counts cover all controller handles, not
only media packets. Maximum encoder time excludes PCM preparation; unit time
includes it. Startup and pause gaps can appear in lifetime maxima, so compare
window deltas and events during confirmed steady playback.

Event kinds: 1 drop (frames, occupancy); 2 zero-fill (frames, occupancy); 3 late
timer (ms, debt); 4 delayed send (wait us, send gap us); 5 recovery (discarded PCM,
discarded debt); 6 flush (handle, 0); 7 USB error (bad=1/short=2, frames); 8 format
(alternate, 0); 9 reserved for Game transitions. Event 10 records the gap in
milliseconds between positive ACL credit reports for the selected AirPods and
the number of packets completed in the latest report. It records gaps of at
least 40 ms during steady, owned AAC-ELD playback, excluding pauses and
reconnects. The controller can return several credits together. Only a receiver
measurement can establish when the corresponding audio was delivered.
Microseconds and counters wrap
modulo u32. History retains its chronological order across serial wrap. No audio
payloads, Bluetooth keys or personal profiles are exported.

From 0.1.76, event 14 (`usb_phase_deficit`) records a persistent accepted-send
deficit during confirmed USB Game Mode playback. It is emitted when the deficit
stays over the receiver budget through the catch-up opportunity and marks the
stream for transport recovery. Its timestamp is the accepted submission that
made that decision. The collector retains the raw `a` and `b` fields and adds:

| Raw field | Decoded field | Meaning |
| --- | --- | --- |
| `a` | `accepted_audio_deficit_us` | Accumulated elapsed time minus accepted audio duration, after crediting catch-up submissions, in microseconds. |
| `b` | `over_budget_us` | Time in microseconds that this deficit has continuously exceeded the 30 ms sender threshold, independent of the selected receiver buffer. |

The event uses the existing 16-byte event record. Feature 11 remains version 1
and exactly 512 bytes, with the same statistics, paging and sticky USB recovery
decision layout. The later recovery decision can record its existing
`stale_send` reason; event 14 distinguishes cumulative phase loss from a single
long submit gap. Neither event field measures actual AirPods buffer occupancy.

These events use the same ring. Version 0.2.2 adds events 21 through 27.

| Event | Meaning |
| --- | --- |
| 15, `usb_zero_restore_restart` | Same fields as 14, with two explicit zero reports and an expired restore. |
| 16, `usb_refill` | Requested frames, signed frames submitted ahead of elapsed time and completion, reserve stop, deferral or failure. |
| 17, `usb_rtp_restart` | Previous sample timestamp and next unsent Apple unit at a fresh numbering boundary. |
| 18, `buffer_write` | Sent target in ms and preceding report revision. |
| 19, `delay_report` | Pending target if any and reported delay in tenths of a millisecond. Timing associates a reply with a write. The report carries no transaction ID. |
| 20, `usb_cancelled_grant` | Time waiting for Bluetooth permission to send and the transport budget, both in ms. |
| 21, `usb_grant_poll` | Time since the last accepted send and age of the pending packet, both in µs, before handing control to queued callbacks. |
| 22, `usb_drain_finish` | Catch-up elapsed in ms and time in µs since the previous grant used for catch-up. |
| 23, `usb_drain_stop` | Same units as event 22 when recovery wins. The second field is all ones if no grant earned an extension. |
| 24, `usb_recovery_stage` | Automatic USB restart step and cumulative elapsed ms since that restart began. |
| 25, `usb_radio_queue` | Classic Bluetooth queue at the trim, first returning grant or automatic USB Suspend and age of the last positive completion on the AirPods link in ms. |
| 26, `usb_stream_repair` | Same-stream repair stage and either skipped source frames or elapsed ms since the trim. |
| 27, `encoder_discard` | PCM frames represented by cancelled encoder work and bytes already queued in the unsent packet. |
| 28, `usb_radio_bus` | CYW43 transport counters and pending age, the first returning grant flag and AirPods link flush count. |

When a player closes and reopens USB audio between tracks, the Pico can
discard unsent silence left over from the previous stream. Earlier firmware
used event 1 for both this cancellation and PCM overflow. From 0.2.2, event
27 distinguishes the two. A cancellation alone gives no evidence that
the controller lost a packet or that the listener missed music.

For event 26, stage 0 (`trim`) gives `skipped_source_frames`, including
any frames already dropped at USB ingress. Count them only once. Stages
1 (`remeasure`), 2 (`complete`), 3 (`fallback`) and 4 (`cancel`) give
`repair_elapsed_ms`. A fallback marks the decision to restart. Use event
24 to check whether the new stream actually started.

Event 25 reads local controller accounting at the cut, at the first
returning grant during recovery and before an automatic Suspend request.
The low three bytes of the first word give the free Classic slots, effective
slot limit and outstanding packets on the AirPods link. Bit 24 indicates
that the shared transmit buffer is reserved. The age in the second word is
all ones when the current link has no active completion history. An unknown
queue produces no event. Zero free slots with every slot on the AirPods link
points to controller backpressure. Free slots with a reserved buffer suggest
checking the local transmit path. A completion can follow a discard, so
these counts cannot confirm delivery to the earbuds.

An automatic USB restart can cancel a waiting packet before the controller
reports a flush. At Suspend acceptance the sender checks for a flush on
the same link since that wait began. A wait over 20 ms with a matching
flush can trigger one bitrate step down when the same stream warms up.
A change of route or owner cancels the pending step. A standalone USB
shortage provides no such evidence.

Event 24 records the beginning of an automatic USB restart (0), Suspend
acceptance (1), encoder reset (2), requesting Start (3), Start acceptance
(4) and the first accepted program packet (5). Step 5 excludes primers.
It cannot establish when sound reached the ears.

Between 3 and 4 the sender can observe two intermediate steps. At 6,
BTstack has taken the signaling grant and entered its wait for a reply.
At 7, the shared packet buffer is free. These observations bound local
queueing time. They can be late if other traffic uses the buffer. Neither
proves radio delivery. A fast reply can arrive before either observation.
Use elapsed times to order the steps.

After the event history rolls over, `usb_automatic_restart` retains the last
attempt, including incomplete attempts. Bytes 464–467 hold its starting
microsecond timestamp. Bytes 468–495 hold seven pairs of little-endian u16
values in step number order (1–7). Each pair records elapsed milliseconds
and total controller flushes across all handles since step 0. Elapsed time
saturates at 65,534 and 65,535 means unobserved. Flush counts saturate at
65,535. The timeline decision has its own timestamp because other recovery
paths can start a new attempt. Manual Restart Audio leaves both records alone.

While a local Suspend blocks sends, only the first USB drop in a burst
uses an event slot. The frame counters still include every discarded frame.

### Retained radio history

After a skip, leave the dongle plugged in and read the last ten recovery
and radio events. Add `--seconds 120` to poll once a second for two minutes.

```shell
python tools/audio_diagnostics.py --serial SERIAL --incident
```

This second ring keeps events 25, 26, 28 and the beginning of each automatic
USB restart (event 24, stage 0). A successful repair is visible even if no
restart occurred. Routine flushes, later restart stages, USB drops and
other traffic only advance the ordinary 512-byte trace. A later stall can
replace earlier entries. Reads leave both histories intact.

Compare the queue and bus samples at the trim, first returning grant and
fallback. Event 28 uses two little-endian 32-bit words. Bits 0–15 of `a`
count blocked transport attempts. Bits 16–29 give the pending time in ms,
saturating at 16,383 and valid only when bit 30 is set. Bit 31 identifies
the first grant after the trim. Bits 0–15 of `b` count bus commits and bits
16–31 count controller flushes on the selected AirPods link. Compare
counter differences modulo 65,536 within the same connection. Blocked
attempts count each CYW43 queue-full reply, including retries. Both bus
counters cover all traffic on the transport. A long pending time indicates
local transport delay. A full controller queue with no pending bus transfer
points farther downstream. Neither counter proves what the AirPods played.
BTstack can issue a synchronous send grant before the application sees the
corresponding credit event. The credit age at that grant can therefore
refer to the previous completion.

USB feature 11 selector 4 returns version 1, stride 16, count and a zero
reserved byte, followed by a little-endian 32-bit `incident_serial` and
`count` ordinary 16-byte events, oldest first. This serial advances only
for retained events and wraps independently of the ordinary trace. Use the
event timestamps to match entries between the two histories.

### Single late USB packet

To measure uninterrupted PC playback, arm the probe just before the passage.
Read it afterward, ideally after pausing. Neither command starts an audio stream.

```shell
python tools/audio_diagnostics.py --serial SERIAL --late-packet arm
python tools/audio_diagnostics.py --serial SERIAL --late-packet read
```

The Pico retains the first interval of at least 29,000 µs between consecutive
single-unit USB AAC-ELD packets in the same encoder, USB and AirPods session.
It adds event 11 (gap µs, RTP timestamp) to the usual ring. The separate snapshot
survives ring rollover, suspend and repeated reads until rearmed or rebooted.
The first eligible submission after arming or a stream change establishes the
baseline. Each control or CDC duration covers a single uninterrupted visit to
the instrumented group, clipped to the interval between submissions.

Feature 11 with one selector byte returns a 76-byte snapshot on USB only.
Selector 1 reads it, selector 2 rearms it. The one-byte feature request still
returns the existing 512-byte event history. All counters and microsecond
timestamps wrap as unsigned 32-bit integers.

| Offset | Contents |
| --- | --- |
| 0..3 | Version 1, state (0 idle, 1 armed, 2 captured), Game Mode phase, clock adjustment running |
| 4..7 | Little-endian AVDTP CID, local SEID, reserved |
| 8 | Submitted RTP timestamp |
| 12..36 | Seven timestamps: previous successful submission, PCM preparation start, encoder start, encoder return, first send request, successful send call entry, successful send return |
| 40..48 | USB input frames received, scheduling debt and PCM queue occupancy, sampled at preparation (all in stereo frames) |
| 52..55 | Bit 0 identifies a matching controller-facing packet and makes the acceptance timestamp valid. Bit 1 makes the commit timestamp valid. Remaining bits and bytes reserved |
| 56, 60 | Controller-facing bus acceptance and commit timestamps. Reading later can reveal an asynchronous commit |
| 64..67 | Longest overlapping group (0 none, 1 control/HID, 2 serial diagnostics) and three reserved bytes |
| 68, 72 | Clipped group start and duration in microseconds |

Failed requests retained for retry are included between the first send request
and the successful call. A successful submission measures Bluetooth stack
acceptance. A matching bus commit measures transfer to the radio. Neither
timestamp measures playback at the ear. A missing bus match leaves these
fields unavailable. Idle and armed replies have no captured timing fields.

Typed feature 12 takes `enabled` 0/1 and returns empty. Zero pauses background
BLE scans for at most 120 seconds. One clears only that diagnostic pause. Normal
microphone, inquiry and suspend pauses retain priority. It does not make BLE a
required companion service or change the default scan policy.

### RTP numbering after a USB audio source delay

During steady USB AAC-ELD playback with the microphone idle, each packet
carries one 10 ms audio unit (480 stereo frames at 48 kHz). During duplex
catch-up a packet can carry two units. From 0.1.75, production playback uses ordinary
outer RTP numbering for every accepted packet in normal and Game Mode. A
source delay alone does not skip packet numbers. Apple audio-unit counters
remain consecutive and media timestamps advance by the encoded sample count.
A refused packet retains its number for retry. These counters continue across
an encoder reset on the same media channel and start over on a new channel.
In 0.1.77, a confirmed USB AAC-ELD Suspend/Start pair also starts fresh
numbering on a retained channel. See [USB return and recovery](#usb-return-and-recovery).

The former gap heuristic used elapsed preparation time and the recorded source
debt to infer a missing unit. Rejecting gaps with a whole source unit still
owed was insufficient: a delayed audio timer could leave its debt snapshot
stale while several units of real PCM remained queued. The 10 December
regression reproduced a five-number skip with no PCM underflow or loss.

LibrePods can observe an incomplete ordinary read that emits no unit. The
Pico's ordinary shortage path instead pads PCM and still emits a full unit;
those samples already advance its timeline. The firmware therefore removes
the inferred-skip policy rather than using PCM underflow as permission to skip.
The pinned SDK's explicit skip API remains covered by its API tests, but the
production audio path no longer calls it with a nonzero skip. Event 12
(`usb_rtp_skip`) stays reserved so older captures retain their meaning.

Event 13 (`usb_duplex_catchup`) records a local catch-up attempt during
simultaneous USB playback and microphone use after the dongle has sent the
150 ms receiver-buffer setting. Its fields count the USB frames already lost at ingress and the source
frames owed just before the attempt. Zero lost frames means the worker can drain
retained audio with its original timing. Check subsequent sends and recovery
events to see whether playback caught up.

On the AirPods Pro 3 9B47 receiver path, packet size matters when a packet
goes missing. In an offline replay, a two-unit packet followed by a missing
one-unit packet advanced the decoder input by 1,920 samples from the start
of the pair. The sender advanced by 1,440. The extra 480 samples persisted
into the next packet. With consecutive sequence numbers, an extra 80 or
125 ms of arrival delay alone left the decoder position unchanged relative
to the sender. A controller credit gap does not establish a missing packet.
Compare packet sizes and sequence continuity before attributing a duplex
glitch to this effect. The replay did not measure audible output.

Send `w` on the serial console before and after a run and read the final
`[ELD_WIDTH]` row. Counters accumulate since boot and wrap at 32 bits.
`singles`, `pairs` and `triples` count ELD packets accepted by the local
stack. `refused` counts failed attempts separately. `changes` counts width
changes between consecutive accepted ELD packets in a stream. `after_pair`
counts all packets after a pair, `pair_single` counts singles after a pair,
and `usb_pair_single` requires both packets to use USB input.

`pair_single_rtp` identifies the latest such single across all inputs.
`pair_single_us` measures the gap from the pair to that single. `pending=1`
means the next send has yet to supply `following_us`. This field starts at
zero for each transition and `following` counts completed measurements.
The `_max_us` fields retain peak gaps since boot. A restart breaks the
sequence. These timings measure local send acceptance only. Check receiver
evidence separately for packet loss.

Run the comparison against the prepared SDK with this command.

```sh
python3 tools/test_rtp_sdk.py --sdk .sdk/pico-sdk --sanitize
```

The pinned-SDK host tests inject delayed preparation and delayed submission
while USB input continues, then check the actual submitted headers and source
sample order. They also cover delayed timer service with real PCM still queued,
refused sends and encoder refresh on the same media channel. These tests
exercise transport accounting; they do not measure acoustic recovery.

The earlier PC-dongle listening comparison held the encoder for 40.9 ms with
ordinary numbering and 40.5 ms with a five-number adjustment. The listener
heard clean audio in both short Game Mode runs, with 100 subsequent packets
in sequence. That observation predates the new regressions and does not
replace a listening check of this change. See the
[10 December investigation](archive/2026-12-10-game-recovery.md).

## Collection and controlled comparisons

Typed feature 13 is an opt-in 400-byte signal/ELD inspection snapshot, available
only with AAC-ELD selected. It includes the latest AU from a packet accepted by
the transport, its AudioSpecificConfig, source/encoder levels and cumulative
nonzero-sample counters. It does not prove radio reception. Use `--inspect` with
the normal collector (explicit capture lease, disabled by default); keep this short encoded program-audio sample local when
sharing sanitized counters. See CONTROL-EXTENSIONS.md for the exact layout.

0.1.22 also records the last main-loop stage, USB IRQ context and ARM fault status
in watchdog scratch 0..3. A watchdog-expiry reboot reports `[HANG]` over CDC;
scratch 4..7 remain owned by the SDK. Requested watchdog resets are labelled
separately. This adds evidence; it does not repair or mask a hang.

Close companion apps to avoid competing HID transactions. On Windows:

```powershell
python tools/audio_diagnostics.py --seconds 60 --serial YOUR_PICO_SERIAL --output capture.jsonl
python tools/audio_profile.py --game off --seconds 60 --serial YOUR_PICO_SERIAL --output game-off.jsonl
python tools/audio_profile.py --scan off --seconds 60 --serial YOUR_PICO_SERIAL --output scan-off.jsonl
```

The collector is read-only. The separate profiling tool changes one test variable
and restores it on completion or a capture exception. A diagnostic scan pause
expires if the host vanishes. The [playback scan policy](GAME-TRANSITION.md)
operates independently. Check `ble_scan_requested` in the trace before
attributing a scan pause to the profiling tool. Profile captures last at most
90 seconds. Each capture stays on one connection. If a command reply is lost,
the tool checks the setting before restoring it, then verifies the result.
A reconnect ends the run as incomplete and prevents writes to the new session.
The collector restricts reads to audio status/performance/trace, validates target
generation and paging, and refuses an already busy transaction. It works on
older firmware with `--legacy`. Files are created exclusively to preserve evidence.

The scripts use the Python standard library. On Linux, allow access to the
matching `hidraw` device. Keep system logs private.

## Hardware checks

Compare the same 48 kHz passage on Windows and Linux at the same playback
level. Record the USB alternative. Check Game Mode on and off, a long
pause, phone takeover and return, and microphone open and close separately.
For a steady run, listen for at least 30 minutes and compare the counters
before and after. Note audible faults even if the counters stayed flat.

A media submission gap longer than the transport budget (60 ms in Game Mode,
150 ms with normal buffering) also requests confirmed recovery from the main loop. Successful submission alone is
not enough to classify a stream as healthy after a long outage. The check is
inactive for startup/pause gaps because the send-history boundary resets with
the stream. Radio receipt remains unobservable through these counters.

## Historical measurements

The [October USB tests](archive/2026-10-usb-audio.md) cover older codec
configurations, microphone contention, startup and playback gaps. Use the
[current recovery policy](#usb-return-and-recovery) for new tests.
