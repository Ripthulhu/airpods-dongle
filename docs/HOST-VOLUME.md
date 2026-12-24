# USB host volume authority

## Native gain

AirPods gain is the rendering volume. The USB firmware preserves native stem
steps, publishes confirmed gain through the existing UAC master Feature Unit,
and forwards explicit host UAC changes as absolute AirPods requests. It does not
generate a relative HID volume key, restore an anchor, or reserve artificial
headroom. Pause, resume and readback alone must not send a gain adjustment.
Master volume does not scale PCM except for explicit mute. Conversation
Awareness can separately reduce playback amplitude without changing gain.

At USB startup, a host can read the cached 0 dB maximum before the first
AirPods gain report and immediately echo it. The dongle acknowledges that
echo locally. The startup rule ends when playback opens, the host edits
the level or the AirPods report their gain. The 500 ms guard on the last
read still applies across speaker open. A direct maximum setting without
a preceding read still works.

An explicit disconnect cancels queued volume writes immediately, even
when the control connection stays open to restore the normal audio buffer.
Only a fresh USB request can wait for the first volume channel, for up to
five seconds from receipt at the USB interface, including time queued
before the Bluetooth task runs. A replacement channel cannot inherit
an old request. When Bluetooth grants permission to send, the dongle
rechecks the selected headset, USB session and latest volume request.
A USB suspend, unmount or newer volume request
can therefore cancel an older command before the next firmware poll. A
command that has already left the dongle cannot be recalled. The one-second
acknowledgement window starts at the send grant. A delayed grant does not
extend the original five-second limit on sending or retrying the request.
If every send grant times out and the command never leaves the dongle,
the last confirmed gain remains valid. Once a command has gone out,
a missing acknowledgement leaves its effect unknown.

During standby, a new USB request may wait for takeover. A later native
volume change cancels that request, even if USB has queued it and the
Bluetooth loop has yet to see it. The dongle keeps waiting for the
AirPods' fresh reading across standby polls. A new explicit USB change
after the gesture still works. A host that reads back and echoes an
unconfirmed request cannot renew it or override the gesture.

For 500 ms after a successful USB volume read, an exact echo of that read
on the same USB session cannot overwrite an unknown or different AirPods
level. This also covers a reply that reaches the Pico between the host's read
and write. A distinct dB edit still works immediately. A new read replaces
the previous one. USB has no way to distinguish a deliberate return to the
exact old value from an echo during this short window.

For a phone paired to the Pico as a music source, a volume request may
arrive before playback starts. Its five-second limit runs from the original
phone request through the final Bluetooth send grant. Waiting for playback
or retrying a busy command does not renew it. This rule applies only to
the Pico's music relay. A phone connected directly to AirPods controls
its own volume.

The five seconds start when the USB control request arrives. Each request
records the current Bluetooth volume channel generation, so even a reused
channel ID cannot revive an earlier request.

USB can reconnect while the Bluetooth volume channel stays open. The
dongle discards obsolete host requests but keeps track of outstanding
Bluetooth replies. This includes a stem change that arrives just after
USB wakes, before the next Bluetooth poll. If a volume report arrives
while a write awaits acknowledgement, the dongle keeps it out of the
USB wake cache until the order is resolved. If the readback times out,
the gain remains unknown until a fresh observation arrives.

Windows advertises hardware volume and mute for this endpoint. On the PC test
host, `IAudioEndpointVolume::QueryHardwareSupport` returned 3. This identifies
the hardware-control path; it is not a measurement of arbitrary application
gain or received PCM amplitude. The existing UAC interrupt reports a changed
master Volume CUR without generating another user gesture.

## When two sliders change the sound

Check whether the app or system mixer attenuates PCM before it reaches USB.
An application slider can alter playback even when hardware gain is in sync.
Compare the same track on the direct USB endpoint and through any virtual
speakers. Keep the player volume fixed. Check whether a stem swipe moves
the USB master control and whether an explicit host change reaches the buds.

The [earlier relay measurements](VOLUME-EVIDENCE.md) show why restoring
the buds to a fixed high gain after each swipe caused an audible rebound
and an early maximum-volume cue. A host should use the native gain path
unless it can delegate its mixer to the physical control, follow the
specific output and undo that delegation when it disconnects.

## Wire contract

Report-2 capability 128 advertises the extension. Use the existing typed report-3
feature framing, command sequence and selected-device generation fencing.

Feature `16` is a one-byte request and returns this exact 24-byte snapshot:

| Offset | Field |
| --- | --- |
| 0 | Version 1 |
| 1 | Flags: known physical gain 1, pending request 2, in-flight request 4, active authority 8, eligible USB/headset scope 16 |
| 2 | Last confirmed physical level 0–127, or 255 if unknown |
| 3 | Desired physical level while pending/in flight, or 255 |
| 4 | Physical-observation revision, u32 little-endian |
| 8 | Authority token, u32; zero unless this USB client owns a current lease |
| 12 | Remaining lease milliseconds, u32 |
| 16 | USB media generation, u32 |
| 20 | Reserved zero, u32 |

Physical observations and requested gain are separate. A successful write RPC
only queues a request; wait for pending/in-flight to clear and confirmed readback.
Revisions identify accepted device observations, not acoustic calibration or
per-ear balance. An AVRCP percentage is not a measured dB scale. Read-only phone
clients may inspect the snapshot but cannot acquire authority or receive its token.

Feature `17` is exactly seven bytes: subcommand 17, action u8, token u32
little-endian, level u8. All successful actions return the same snapshot.

| Action | Token | Level | Effect |
| --- | --- | --- | --- |
| 0 acquire | 0 | 0 | Acquire without changing gain; response contains a new nonzero token |
| 1 renew | Current token | 0 | Refresh lease |
| 2 release | Current token | 0 | Cancel unsent authority writes and end authority |
| 3 set | Current token | 0–127 | Queue absolute physical gain and refresh lease |

Only the USB client may manage authority. Acquisition requires a connected,
selected, owned headset and an available USB audio route, known gain, and no
pending volume write or native readback. Retry busy without
replaying stale desired values. All malformed values are rejected before mutation.

The lease lasts five seconds; renew at most every two seconds. It is scoped to
USB media generation, report-2 control generation, selected peer and AVRCP CID.
Pause/resume preserves the scope. USB/session/peer/channel/ownership loss, client
disconnect or expiry revokes it. The same token cannot be reused after revocation.
This independent lease does not block unrelated settings for thirty seconds.

## Gain behavior and failure handling

While leased, the firmware sends no HID volume steps, performs no anchor repair
or headroom adjustment, and does not use UAC volume initialization as another
physical-gain request. Native stem gain remains native; its fresh readback is
available to the host bridge. Accepted physical writes and device observations
advance the revision. Host notifications must update the host's state without
echoing another adjustment back to the dongle.

On the standalone USB route, a native volume change starts a fresh AirPods
readback. A Windows SET already queued in the USB task waits for that readback.
The firmware compares the USB revision at the native change with the queued
revision, so a newer stem change wins while a later deliberate Windows SET
still applies. When another SET is in flight, its acknowledgement helps
distinguish a stem change from an echo. After a handoff with no known
baseline, the first fresh reading following a native change takes priority
over older queued USB writes. An initial reading alone leaves them intact. The
Bluetooth loop publishes the confirmed gain separately from pending requests.
USB resume uses that snapshot for the first GET_CUR, even when Windows wakes
the bus before another control poll or a previous host lease has ended.
If the gain is unknown, the dongle ignores an echoed read until it receives
a different request or a fresh gain report. Phone relay volume registration
receives the same confirmed gain even when the exact USB dB value is retained.

If the Bluetooth stack cannot register for volume notifications or its
initial reply is missing for 250 ms, the dongle can register once more
while it owns the route. This only asks for a reading. A rejection ends
the attempt, and a failed retry leaves the gain unconfirmed. A later
successful report allows a new change to get its own retry.

AVRCP uses a short transaction label to match replies. Other commands can
cycle through all the intervening labels before the next volume request.
The controller skips the immediately preceding volume label in that case,
so a delayed reading or rejection for the old request cannot answer its
replacement.

Release or uncertain loss cancels unsent authority writes and retains actual
gain. An already transmitted AVRCP command may finish; it must not be retried
after revocation. UAC feedback remains quiet for the rest of
that USB session because the firmware cannot know whether the host restored its
software mixer. A new valid lease may adopt fresh gain; a new USB session returns
to the standalone policy. Expiry never raises gain or restores an old anchor.
