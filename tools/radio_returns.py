# SPDX-License-Identifier: GPL-3.0-only
"""Passive USB selector 8. Times, queue cursors and counters only."""
from collections import Counter
import struct

HEADER = struct.Struct('<4B4I')
WINDOW = struct.Struct('<3IH6B4s')
REPORT = struct.Struct('<2I3H6B')
NEGOTIATION = struct.Struct('<6I8B')
WIDTH = WINDOW.size + 4 * REPORT.size
MASK = 0xffffffff


def _window(data, at):
    serial, end, duration, age, size, channels, scan, priority, role, closed, handles = WINDOW.unpack_from(data, at)
    if (duration < 40000 or not 1 <= size <= 4 or closed > 3 or (size == 4) != (closed == 1)
            or (channels != 255 and channels > 79)
            or any(x not in (0, 1, 255) for x in (scan, priority, role))):
        raise ValueError('Invalid credit window')
    reports = []
    stamp = end
    for i in range(size):
        first, last, delta, reader, writer, credits, outstanding, sent, flags, flushes, pb = (
            REPORT.unpack_from(data, at + WINDOW.size + i * REPORT.size))
        if (not credits or not 1 <= handles[i] <= 63 or delta >= 40000 or (not i and delta)
                or flags & ~63 or pb > 15
                or bool(sent) != bool(pb) or (not sent and (first or last))
                or (sent == 1 and first != last) or (flags & 8 and outstanding != 255)):
            raise ValueError('Invalid credit report')
        if flags & 4:
            if (reader, writer) != (65535, 65535):
                raise ValueError('Expected missing ring sample')
            reader = writer = depth = None
        else:
            if reader >= 4096 or writer >= 4096 or (reader | writer) & 3:
                raise ValueError('Invalid controller ring positions')
            depth = (writer - reader) & 4095
        stamp = (stamp + delta) & MASK
        reports.append(dict(end_us=stamp, delta_us=delta if i else duration, credits=credits,
                            outstanding_before=None if flags & 8 else outstanding, tx=sent,
                            first_tx_us=first if sent else None, last_tx_us=last if sent else None,
                            reader=reader, writer=writer, buffered_bytes=depth, boundary_mask=pb,
                            flags=flags, flushes=flushes, handles=handles[i]))
    return dict(serial=serial, end_us=end, duration_us=duration, reports=reports,
                state=('collecting', 'complete', 'next_gap', 'interrupted')[closed],
                channels=None if channels == 255 else channels,
                map_age_ms=None if age == 65535 else age, scan=scan, priority=priority, role=role)


def _negotiation(data, at, serial):
    stamp, rate, bucket, latency, host, priority, event, status, role, service, direction, seen, pending, flags = (
        NEGOTIATION.unpack_from(data, at))
    if (event not in (0x0d, 0x21) or role not in (0, 1, 255) or seen & ~7
            or pending & ~3 or pending & ~seen):
        raise ValueError('Invalid controller negotiation')
    flow = event == 0x21
    return dict(serial=serial, at_us=stamp, event=event, status=status, role=role,
                latency_us=None if status else latency, token_rate=None if status else rate,
                bucket=bucket if flow and not status else None, flags=None if status else flags,
                direction=direction if flow and not status else None, service=None if status else service,
                host_request_us=host if seen & (2 if flow else 1) else None,
                priority_request_us=priority if seen & 4 else None, local_pending=pending)


def decode_returns(data):
    if len(data) < HEADER.size:
        raise ValueError('Missing credit history header')
    ver, width, n, k, epoch, stamp, serial, event_serial = HEADER.unpack_from(data)
    tail = HEADER.size + WIDTH * n
    if (ver != 1 or width != WIDTH or n > 4 or k > 2 or len(data) != tail + k * NEGOTIATION.size):
        raise ValueError('Unsupported credit history')
    windows = [_window(data, HEADER.size + i * WIDTH) for i in range(n)]
    windows.sort(key=lambda w: (serial - w['serial']) & MASK, reverse=True)
    if (len({w['serial'] for w in windows}) != n or (windows and windows[-1]['serial'] != serial)
            or any(w['state'] == 'collecting' for w in windows[:-1])):
        raise ValueError('Inconsistent credit history')
    events = [_negotiation(data, tail + i * NEGOTIATION.size, (event_serial - k + i + 1) & MASK)
              for i in range(k)]
    return dict(epoch=epoch, snapshot_us=stamp, serial=serial, event_serial=event_serial,
                windows=windows, negotiations=events)


def _pattern(window):
    reports = window['reports']
    if any(r['flags'] & 15 for r in reports):
        return 'flagged'
    if any(r['credits'] > r['outstanding_before'] for r in reports):
        return 'credit_underflow'
    if window['state'] != 'complete':
        return 'incomplete'
    if any(r['credits'] != 2 for r in reports):
        return 'other_counts'
    if any(r['handles'] != 1 for r in reports) or any(r['flags'] & 48 for r in reports[1:]):
        return 'mixed_traffic'
    # A single-handle completion occupies 12 aligned bytes in this transport.
    # Require exact cursor progression, not just matching queue sizes.
    first = reports[0]
    if all(r['reader'] == (first['reader'] + 12*i) & 4095 for i, r in enumerate(reports)):
        if first['buffered_bytes'] == 48 and all(r['writer'] == first['writer'] for r in reports):
            return 'four_pairs_already_buffered'
        if all(r['buffered_bytes'] == 12 for r in reports):
            return 'four_pairs_one_visible_at_a_time'
    return 'other_positions'


# BTstack's configured ceiling. The effective limit may be lower. A successful
# transport write still says nothing about airtime or the controller's queue.
ACL_LIMIT = 8


def account_writes(window, gap):
    """Reconstruct written, uncredited ACL packets before each of four returns."""
    reports = window['reports']
    if window['state'] != 'complete' or len(reports) != 4:
        return {'state': 'incomplete'}
    if not gap or any(gap[k] != window[k] for k in ('end_us', 'duration_us', 'scan')) or any(
            gap[k] != reports[0][k] for k in ('tx', 'credits', 'end_us')):
        return {'state': 'unmatched'}
    if (gap['flags'] or gap['errors'] or gap['flushes'] or
            any(r['flags'] & ~48 or r['handles'] != 1 or r['flushes'] or
                r['outstanding_before'] is None for r in reports)):
        return {'state': 'excluded'}

    # One accepted packet may be waiting for the bus. Try both initial
    # possibilities. Each credit consumes a write, each bus TX adds one.
    first = reports[0]
    candidates = [[first['outstanding_before'] - pending] for pending in (0, 1)
                  if first['outstanding_before'] - pending - first['tx'] < ACL_LIMIT]
    end = (window['end_us'] - window['duration_us']) & MASK
    for i, r in enumerate(reports):
        size, sent, returned = r['outstanding_before'], r['tx'], r['credits']
        span = r['delta_us']
        if (not 0 < returned <= size <= ACL_LIMIT or not 0 <= sent <= ACL_LIMIT or
                (r['end_us'] - end) & MASK != span or (i and span >= 40000)):
            return {'state': 'inconsistent'}
        if sent:
            start = (r['first_tx_us'] - end) & MASK
            last = (r['last_tx_us'] - end) & MASK
            if (not start <= last <= span or not 1 <= r['boundary_mask'].bit_count() <= sent
                    or (sent == 1 and start != last)):
                return {'state': 'inconsistent'}
        elif r['first_tx_us'] is not None or r['last_tx_us'] is not None or r['boundary_mask']:
            return {'state': 'inconsistent'}
        if i:
            prev = reports[i-1]
            # A pending packet cannot disappear without a write.
            if size < prev['outstanding_before'] - prev['credits']:
                return {'state': 'inconsistent'}
            for path in candidates:
                path.append(path[-1] - prev['credits'] + sent)
        candidates = [p for p in candidates if size - p[-1] in (0, 1) and p[-1] >= max(sent, returned)]
        end = r['end_us']
    if len(candidates) != 1:
        return {'state': 'ambiguous' if candidates else 'inconsistent'}
    written, = candidates
    result = dict(state='resolved', uncredited_writes=written,
                  pending=[r['outstanding_before'] - n for r, n in zip(reports, written)])
    if written[0] == ACL_LIMIT and first['tx']:
        result['eight_written_us'] = (first['end_us'] - first['last_tx_us']) & MASK
    return result


class ReturnHistory:
    """Merge partial reads by link and gap serial, retaining separate loss counts."""
    def __init__(self):
        self.windows = {}
        self.gaps = {}
        self.variants = set()
        self.events = {}
        self.last = None
        self.counts = Counter()

    def add(self, row):
        # Selector 8 can advance several gaps during the second USB read.
        # Match across rows within this capture, never by row position.
        if row.get('eligible'):
            if 'priority_build' in row:
                self.variants.add(('ordinary', 'test_priority')[row['priority_build']])
            for j, gap in enumerate(reversed(row['gaps'])):
                self.gaps[row['epoch'], (row['serial']-j) & MASK] = gap
        if row.get('credits_unchanged'):
            self.counts['unchanged_skips'] += 1
        if row.get('credits_busy'):
            self.counts['busy'] += 1
        if row.get('credits_timeout'):
            self.counts['device_timeout'] += 1
        if row.get('credits_link_changed'):
            self.counts['link_changed'] += 1
        detail = row.get('credit_history')
        if detail is None:
            return
        epoch = detail['epoch']
        self.counts['reads'] += 1
        if self.last and self.last['epoch'] == epoch:
            spacing = (detail['snapshot_us'] - self.last['snapshot_us']) & MASK
            self.counts['max_read_interval_us'] = max(self.counts['max_read_interval_us'], spacing)
        if 'snapshot_us' in row:
            lag = (detail['snapshot_us'] - row['snapshot_us']) & MASK
            self.counts['max_snapshot_lag_us'] = max(self.counts['max_snapshot_lag_us'], lag)
        for items, serial, dest, label in (
                ('windows', 'serial', self.windows, 'windows'),
                ('negotiations', 'event_serial', self.events, 'negotiations')):
            if self.last and self.last['epoch'] == epoch:
                advance = (detail[serial] - self.last[serial]) & MASK
                present = sum(((detail[serial] - x['serial']) & MASK) < advance for x in detail[items])
                self.counts['missed_' + label] += advance - present
            for item in detail[items]:
                dest[epoch, item['serial']] = dict(item, epoch=epoch)
        self.last = detail

    def match_waits(self, snapshot, intervals):
        """Join one selector 5 snapshot from the same run. Never match by recency."""
        result = []
        for w in snapshot['records']:
            age = w['trigger_to_return_us']
            wait = w['wait_ms_at_trigger']
            item = dict(epoch=w['link_epoch'], end_us=w['first_return_us_wrapped'],
                        wait_estimate_us=wait*1000+age if age is not None and wait < 65535 else None)
            result.append(item)
            if not (w['last_credit_valid'] and w['returned']) or w['closed_before_return']:
                item['state'] = 'incomplete'
                continue
            if self.variants != {snapshot['variant']}:
                item['state'] = 'unknown_or_mixed_build'
                continue
            matches = [key for key, g in self.gaps.items()
                       if key[0] == w['link_epoch'] and g['end_us'] == w['first_return_us_wrapped']
                       and g['duration_us'] == w['credit_gap_us']
                       and g['tx'] == w['tx_airpods_acl'] and g['credits'] == w['first_returned_slots']
                       and g['consumed'] == w['tx_consumed_bytes'] and g['max_poll_us'] == w['max_poll_gap_us']]
            if len(matches) != 1:
                item['state'] = 'ambiguous' if matches else 'unmatched'
                continue
            key, = matches
            g = self.gaps[key]
            item.update(state='matched', serial=key[1], gap_us=g['duration_us'],
                        at_trigger=dict(free=w['free_acl_slots'], limit=w['effective_acl_limit'],
                                        outstanding=w['airpods_outstanding_acl_packets']),
                        flags=g['flags'], errors=g['errors'], flushes=g['flushes'])
            if key in self.windows:
                item['writes'] = account_writes(self.windows[key], g)
            if 'service' in g:
                item['service'] = g['service']
            for i, interval in enumerate(intervals):
                if key[0] == interval['epoch'] and key[1] in interval['covered_gaps']:
                    item['retry_interval_index'] = i
        return result

    def summary(self):
        if not self.counts:
            return {}
        counts = Counter()
        severe = []
        accounting = Counter()
        eight = []
        for key, w in self.windows.items():
            pattern = _pattern(w)
            counts[pattern] += 1
            ledger = account_writes(w, self.gaps.get(key))
            accounting[ledger['state']] += 1
            if ledger['state'] == 'resolved' and w['reports'][0]['outstanding_before'] == ACL_LIMIT:
                eight.append(dict(epoch=w['epoch'], serial=w['serial'], end_us=w['end_us'],
                                  duration_us=w['duration_us'], **ledger))
            if w['duration_us'] >= 90000:
                reports = w['reports']
                severe.append(dict(epoch=w['epoch'], serial=w['serial'], end_us=w['end_us'],
                                   duration_us=w['duration_us'], pattern=pattern, state=w['state'], writes=ledger,
                                   role=w['role'], scan=w['scan'], priority=w['priority'],
                                   channels=w['channels'], map_age_ms=w['map_age_ms'],
                                   credits=[r['credits'] for r in reports],
                                   buffered_bytes=[r['buffered_bytes'] for r in reports],
                                   follow_us=[r['delta_us'] for r in reports[1:]],
                                   acl_submitted=[r['tx'] for r in reports],
                                   outstanding_before=[r['outstanding_before'] for r in reports],
                                   flushes=sum(r['flushes'] for r in reports)))
        return dict(credit_history=dict(counts=dict(self.counts), patterns=dict(counts),
                                        accounting=dict(accounting), eight_reserved=eight,
                                        severe=severe, negotiations=list(self.events.values())))
