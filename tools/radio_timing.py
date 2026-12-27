#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Collect only link timing, never audio. Requires AIRPODS_RADIO_STUDY."""
import argparse
import json
import random
import struct
import sys
import time
from contextlib import closing, nullcontext
from itertools import cycle

from audio_diagnostics import Hid, RequestRejected, connection_generation, typed_request
from radio_returns import decode_returns

HEADER = struct.Struct('<4B3I4B2H5I4B')
GAP = struct.Struct('<4I2H8B')
RETRY = struct.Struct('<4B6I')
SERVICE = struct.Struct('<3I4B')
DETAIL = struct.Struct('<4B5I2H32HIBB10sI')
CHANNEL_HEADER = struct.Struct('<4B5IH10s')
CHANNEL_STATUS = ('ok', 'idle', 'busy', 'cooldown', 'asleep', 'io_error', 'slow',
                  'classification_changed', 'invalid')
CHANNEL_BANKS = ('rx_g', 'rx_b', 'rx_m', 'survey_raw', 'mark', 'hold')
# Version 2 uses the request selector to identify the three returned banks.
CHANNEL_FORMATS = {13: (1, None, CHANNEL_BANKS),
                   14: (2, 'rx', CHANNEL_BANKS[:3]),
                   15: (2, 'survey', CHANNEL_BANKS[3:])}
COMMANDS = ('scan_stop', 'scan_start', 'rssi', 'afh', 'quality', 'power', 'other')
RETRY_FIELDS = ('version state error accepted sequence sent_us reply_us total '
                'start_serial end_serial').split()
FIELDS = ('version width count eligible epoch snapshot_us serial scan priority mode role '
          'mode_interval offset start_us native_at_us request_us reply_us ticks state error '
          'priority_build reserved').split()
INTERVAL = ('end_us duration_us max_poll_us last_peer_age_us consumed pending '
            'tx rx other credits scan flags flushes errors').split()


def decode(data):
    if len(data) < HEADER.size:
        raise ValueError('Missing radio timing header')
    row = dict(zip(FIELDS, HEADER.unpack_from(data)))
    if (row['version'] != 1 or row['width'] != GAP.size or row['count'] > 14
            or len(data) != HEADER.size + row['count'] * GAP.size
            or row['eligible'] > 1 or row['priority_build'] > 1 or row['reserved']
            or row['state'] > 7 or row['ticks'] >= 1 << 28 or row['offset'] >= 1 << 15
            or (row['state'] == 7) != bool(row['error'])
            or any(row[k] not in (0, 1, 255) for k in ('scan', 'priority', 'role'))
            or (row['eligible'] and (row['role'] or row['mode']))):
        raise ValueError('Unsupported radio timing report')
    row['gaps'] = []
    for values in GAP.iter_unpack(data[HEADER.size:]):
        gap = dict(zip(INTERVAL, values))
        if (gap['duration_us'] < 40000 or gap['scan'] not in (0, 1, 255)
                or not gap['credits'] or gap['flags'] & ~7):
            raise ValueError('Invalid radio completion interval')
        row['gaps'].append(gap)
    return row


def decode_service(data):
    if len(data) < HEADER.size + RETRY.size:
        raise ValueError('Missing retry extension')
    n = data[2]
    split = HEADER.size + n * GAP.size
    if n > 9 or len(data) != split + n * SERVICE.size + RETRY.size:
        raise ValueError('Invalid radio service history')
    row = decode(data[:split])
    for gap, values in zip(row['gaps'], SERVICE.iter_unpack(data[split:-RETRY.size])):
        stop, reply, adv, commands, count, status, flags = values
        if (commands & 128 or flags & ~7 or (not commands & 1 and (stop or flags & 2))
                or (not flags & 1 and (reply or status or flags & 4)) or (adv and not count)):
            raise ValueError('Invalid radio service flags')

        def age(stamp, present):
            if not present:
                return None
            elapsed = (gap['end_us']-stamp) & 0xffffffff
            if elapsed > gap['duration_us']:
                raise ValueError('Service marker outside credit gap')
            return elapsed

        gap['service'] = dict(commands=[name for i, name in enumerate(COMMANDS) if commands & (1 << i)],
                              advertising_events=count, last_advertising_age_us=age(adv, count),
                              stop_age_us=age(stop, commands & 1), reply_age_us=age(reply, flags & 1),
                              stop_status=status if flags & 1 else None,
                              repeated_stop=bool(flags & 2), repeated_reply=bool(flags & 4))
    r = dict(zip(RETRY_FIELDS, RETRY.unpack_from(data, len(data)-RETRY.size)))
    if (r['version'] != 1 or r['state'] > 4 or r['accepted'] > 1
            or (r['accepted'] and (r['state'] != 1 or not row['eligible']))
            or bool(r['error']) != (r['state'] == 4)
            or (r['state'] != 3 and (r['total'] or r['reply_us'] or r['end_serial']))
            or (r['state'] <= 1 and (r['sent_us'] or r['start_serial']))
            or (r['state'] == 3 and (r['reply_us']-r['sent_us']) & 0xffffffff > 1000000)):
        raise ValueError('Invalid controller retry sample')
    row['retry'] = r
    return row


def decode_detail(data):
    if len(data) < HEADER.size + RETRY.size + DETAIL.size or data[2] > 7:
        raise ValueError('Invalid radio detail history')
    row = decode_service(data[:-DETAIL.size])
    r = row['retry']
    (version, state, error, paired, requested, sent, reply, start, end, ratio, score,
     *histogram, age, mode, valid, channel_map, wait_serial) = DETAIL.unpack_from(data, len(data)-DETAIL.size)
    if (version != 1 or state > 4 or paired > 1 or valid > 1
            or bool(error) != (state == 4)
            or (paired and not r['state']) or (r['accepted'] and not paired)
            or bool(state) != (paired and r['state'] == 3)
            or (r['state'] != 3 and (ratio or score))
            or (state <= 1 and (sent or start))
            or (state != 3 and (reply or end or any(histogram)))
            or (valid and (mode > 1 or channel_map[-1] & 128))):
        raise ValueError('Invalid controller detail sample')
    # FCED and FDCE share a single deadline. Summing unsigned deltas checks
    # ordering across 32-bit timer wrap without treating zero as a missing time.
    if paired and r['state'] in (2, 3):
        stamps = [requested, r['sent_us']]
        if r['state'] == 3:
            stamps.append(r['reply_us'])
        if state in (2, 3):
            stamps.append(sent)
        if state == 3:
            stamps.append(reply)
        if sum((b-a) & 0xffffffff for a, b in zip(stamps, stamps[1:])) > 1000000:
            raise ValueError('Invalid controller detail timing')
    row['detail'] = dict(version=version, state=state, error=error, paired=paired,
                         requested_us=requested, sent_us=sent, reply_us=reply,
                         start_serial=start, end_serial=end,
                         ratio=ratio if r['state'] == 3 else None,
                         rx_score_raw=score if r['state'] == 3 else None,
                         histogram=histogram if state == 3 else None,
                         map_age_ms=age if valid else None, afh_mode=mode if valid else None,
                         map_valid=valid, afh_map=channel_map.hex() if valid else None,
                         wait_serial=wait_serial)
    return row


def decode_channels(data, selector=13):
    """Signed survey levels and raw classifier weights. No packet delivery attribution."""
    if selector not in CHANNEL_FORMATS:
        raise ValueError('Unknown channel selector')
    expected_version, group, banks = CHANNEL_FORMATS[selector]
    if len(data) < CHANNEL_HEADER.size:
        raise ValueError('Missing channel header')
    version, state, scan, mode, epoch, start, cost, serial, age, passes, mask = CHANNEL_HEADER.unpack_from(data)
    if (version != expected_version or state >= len(CHANNEL_STATUS) or scan not in (0, 1, 255)
            or mode not in (0, 1, 255) or mask[-1] & 128
            or (mode == 255 and (any(mask) or age != 0xffffffff))
            or len(data) != CHANNEL_HEADER.size + (0 if state else 79 * len(banks))
            or (not state and cost >= 500) or (state in (1, 2, 3) and cost)):
        raise ValueError('Invalid channel snapshot')
    row = dict(status=CHANNEL_STATUS[state], epoch=epoch, start_us=start, duration_us=cost,
               gap_serial=serial, scan=scan, afh_mode=None if mode == 255 else mode,
               map_age_ms=None if mode == 255 else age, afh_map=None if mode == 255 else mask.hex())
    if group:
        row['group'] = group
    if state:
        return row
    row['classification_pass'] = passes
    for i, key in enumerate(banks):
        row[key] = list(struct.unpack_from('79b' if key == 'survey_raw' else '79B',
                                           data, CHANNEL_HEADER.size + i*79))
    if 'rx_g' in row and (max(row['rx_g']) >= 254 or max(row['rx_b'] + row['rx_m']) == 255):
        raise ValueError('Invalid classifier weights')
    return row


def capture(device, seconds, clocks, credits=False, retries=False, events=False, detail=False,
            channels=False, channel_groups=False):
    channel_enabled = channels or channel_groups
    if channel_enabled and ((channels and channel_groups) or clocks or retries or events or detail):
        raise ValueError('Use a separate run for channel snapshots')
    channel_selectors = cycle((14, 15) if channel_groups else (13,))
    channel_selector = next(channel_selectors)
    if detail and events:
        raise ValueError('Use separate runs for passive events and controller detail')
    retries = retries or detail
    extended = retries or events
    if clocks and extended:
        raise ValueError('Use separate runs for clocks and controller events')
    generation = connection_generation(device)
    jitter = random.Random(80)
    begun = time.monotonic()
    next_probe = begun
    cooldown_until = begun
    wait_serial = None
    retry_enabled = retries
    active_sample = None
    eligible_since = epoch = None
    interval = .157 if credits or extended else .523
    last_complete = None
    refresh_after = begun
    while time.monotonic() - begun < seconds:
        now = time.monotonic()
        # The clock request returns a snapshot too. Give USB playback two seconds
        # to settle, and never retry an uncertain request immediately.
        ask = ((clocks or retry_enabled) and eligible_since is not None
               and now - eligible_since >= 2 and now >= next_probe
               and not (detail and active_sample is not None))
        if ask:
            # At 523 1/3 ms per read, 72 reads land on the same 80 ms phase.
            # Spread deadlines across several reads without adding USB traffic.
            next_probe = now + (jitter.uniform(2.5, 3.5) if retries else 37.3 + jitter.uniform(0, 1.6))
            cooldown_until = now + 2
        selector = (11 if detail else 9 if extended else 6) + int(ask)
        try:
            report = typed_request(device, bytes((11, selector)), generation)
            row = decode_detail(report) if detail else decode_service(report) if extended else decode(report)
        except RequestRejected as exc:
            # A timed-out passive USB read costs one sample. Keep the
            # discontinuity explicit and never replay a clock request.
            if exc.code != 2 and (exc.code != 5 or (ask and not detail)):
                raise
            if detail and ask and exc.code == 5:
                # The device may have accepted the request before USB timed out.
                retry_enabled = False
            eligible_since = None
            yield {'time': time.time(), 'busy': True, 'device_timeout': exc.code == 5}
        else:
            if detail:
                # An existing wait count at startup or a new link is a baseline.
                # Advance the next scheduled read, never add a second USB poll.
                serial = row['detail']['wait_serial']
                if row['eligible'] and epoch == row['epoch'] and serial != wait_serial and not ask:
                    next_probe = min(next_probe, cooldown_until)
                wait_serial = serial
            if not row['eligible']:
                eligible_since = None
            elif epoch != row['epoch'] or eligible_since is None:
                eligible_since = now
            epoch = row['epoch']
            if channel_enabled and eligible_since is not None and now-eligible_since >= 2 and now >= next_probe:
                # This is a separate USB snapshot. A busy reply did no radio work.
                spacing = jitter.uniform(3.2, 4.2)
                try:
                    reply = typed_request(device, bytes((11, channel_selector)), generation)
                    sample = decode_channels(reply, channel_selector)
                except RequestRejected as exc:
                    if exc.code not in (2, 5):
                        raise
                    row['channel_read'] = 'usb_busy' if exc.code == 2 else 'usb_timeout'
                    if exc.code == 5:
                        channel_enabled = False
                else:
                    if sample['epoch'] != epoch:
                        row['channel_read'] = 'link_changed'
                        eligible_since = None
                    else:
                        row['channel_read'] = sample['status']
                        row['channel_snapshot'] = sample
                        if sample['status'] == 'ok':
                            channel_selector = next(channel_selectors)
                        elif sample['status'] == 'busy':
                            spacing = jitter.uniform(.5, .9)
                    if sample['status'] in ('io_error', 'slow', 'invalid'):
                        channel_enabled = False
                # The preceding passive USB read can take seconds under contention.
                # Count from completion and advance groups only on valid data.
                next_probe = time.monotonic() + spacing
            if retries:
                row['retry_requested'] = bool(ask)
                # Leave the rest of the capture passive after an HCI failure.
                # Ignore a failed result retained from a previous recording.
                if row['retry']['accepted']:
                    active_sample = (epoch, row['retry']['sequence'])
                elif active_sample != (epoch, row['retry']['sequence']):
                    active_sample = None
                elif row['retry']['state'] == 4 or (detail and row['detail']['state'] == 4):
                    retry_enabled = False
                elif detail and row['detail']['state'] == 3:
                    active_sample = None
            # The full response can cost 56 USB transfers. The timing header
            # already tells us when another gap starts. A partial window still
            # needs following, and negotiations can change without a new gap.
            if credits and now < refresh_after and last_complete == (epoch, row['serial']):
                row['credits_unchanged'] = True
            elif credits:
                last_complete = None
                # This is a separate, passive snapshot. Never join it across
                # a reconnect or discard a good clock row if the second RPC is busy.
                try:
                    history = decode_returns(typed_request(device, bytes((11, 8)), generation))
                except RequestRejected as exc:
                    if exc.code not in (2, 5):
                        raise
                    row['credits_busy' if exc.code == 2 else 'credits_timeout'] = True
                else:
                    if history['epoch'] == epoch:
                        row['credit_history'] = history
                        if not any(w['state'] == 'collecting' for w in history['windows']):
                            last_complete = epoch, history['serial']
                            refresh_after = now + .523
                    else:
                        row['credits_link_changed'] = True
            yield dict(row, time=time.time(), requested=bool(ask and clocks))
        time.sleep(max(0, min(now + interval, begun + seconds) - time.monotonic()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial')
    parser.add_argument('--credits', action='store_true',
                        help='Also collect rapid follow-up reports and controller ring positions over USB')
    parser.add_argument('--seconds', type=int, default=5)
    probes = parser.add_mutually_exclusive_group()
    probes.add_argument('--clocks', action='store_true',
                        help='Also sample the central clock and ask the AirPods for a clock offset')
    probes.add_argument('--events', action='store_true',
                        help='Passively include BLE event counts, command types and scan stop timing')
    probes.add_argument('--retries', action='store_true',
                        help='Include events and sample .0076 Classic transmit retries about every 3 s')
    probes.add_argument('--detail', action='store_true',
                        help='Include retries, receive score, AFH map and .0076 packet histogram')
    probes.add_argument('--channels', action='store_true',
                        help='Sample .0076 Classic receive weights and channel survey inputs over USB')
    probes.add_argument('--channel-groups', action='store_true',
                        help='Alternate independent .0076 receive and survey snapshots over USB')
    parser.add_argument('--output', help='New JSONL file (default stdout)')
    args = parser.parse_args()
    if (args.seconds <= 0 or (args.clocks and args.seconds < 5)
            or ((args.retries or args.detail or args.channels or args.channel_groups) and args.seconds < 8)):
        parser.error('Use a positive duration, at least 5 seconds with --clocks or 8 with --retries, '
                     '--detail, --channels or --channel-groups')
    with closing(Hid(args.serial)) as device, (
            open(args.output, 'x', encoding='utf-8') if args.output else nullcontext(sys.stdout)) as output:
        for row in capture(device, args.seconds, args.clocks, args.credits, args.retries, args.events,
                           args.detail, args.channels, args.channel_groups):
            print(json.dumps(row, separators=(',', ':')), file=output, flush=True)


if __name__ == '__main__':
    main()
