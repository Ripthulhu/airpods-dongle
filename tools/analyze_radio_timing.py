#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Compare the phase of 40+ ms credit gaps against the Pico and both Classic clocks."""
import argparse
import cmath
from collections import Counter
import json
import math

from radio_returns import ReturnHistory

MASK = (1 << 32) - 1
CYCLE = 80000
HIT_US = 10000
TICK_US = 312.5
OFFSET_US = 1250
# A minimum replication check, not a significance threshold. Successive
# bursts may still be correlated, including through a common clock read.
MIN_BURSTS = 5


def delta(us):
    return (us + CYCLE / 2) % CYCLE - CYCLE / 2


def center(values, period=CYCLE):
    z = sum(cmath.exp(1j * math.tau * t / period) for t in values) / len(values)
    return cmath.phase(z) * period / math.tau % period, abs(z)


def clock(row, now, requested_at=None):
    # The 28-bit native wrap and 15-bit offset wrap are whole 80 ms cycles.
    # Reject slow transactions and reordered replies.
    if row['state'] != 6:
        return None
    start, native, request, reply = [now - ((now - row[k]) & MASK) for k in
                                     ('start_us', 'native_at_us', 'request_us', 'reply_us')]
    if not (now - 2000000 <= start <= native <= request <= reply <= now
            and native - start <= 4000 and reply - request <= 100000 and reply - start <= 1000000):
        return None
    if requested_at is not None and (start < requested_at or reply - requested_at > 1000000):
        return None
    midpoint = (native + start) / 2
    local = row['ticks'] * TICK_US - midpoint
    return midpoint, local % CYCLE, (local + row['offset'] * OFFSET_US) % CYCLE, (native - start) / 2


def score(points):
    # Freeze the first 30 short gap phases. Never fit a phase to a severe stall.
    short = [i for i, p in enumerate(points) if p[1] <= 55000]
    if len(short) < 30:
        return {}
    result = {}
    for axis, name in enumerate(('pico', 'controller', 'airpods'), 2):
        training = [points[i][axis] for i in short[:30]]
        phase, strength = center(training)
        tests = points[short[29] + 1:]
        counts = {}
        for label, lo, hi in (('short', 40000, 55000), ('medium', 55001, 89999),
                              ('long', 90000, math.inf)):
            errors = [abs(delta(p[axis] - phase)) for p in tests if lo <= p[1] <= hi]
            counts[label] = {'within_10ms': sum(d <= HIT_US for d in errors), 'total': len(errors)}
        result[name] = dict(phase_ms=round(phase / 1000, 3), strength=round(strength, 3), **counts)
    return result


def direct(a, b, serials, period=CYCLE):
    # Dropping an invalid gap or filtering by scan state can turn two
    # 40 ms spacings into an apparent 80 ms pair. Check the original order.
    return (abs(b[0] - a[0] - period) <= HIT_US and
            (serials is None or ((serials[b[0]] - serials[a[0]]) & MASK) == 1))


def direct_neighbors(points, serials=None, period=CYCLE):
    return sum(direct(a, b, serials, period) for a, b in zip(points, points[1:]))


def short_bursts(points, samples, training, serials=None):
    # Keep the per-gap scores descriptive. Check the first short gap and
    # the first direct pair of short gaps separately, at most once per burst.
    counts = dict(training=0, held_out=0, separated=0, controller_only=0, airpods_only=0)
    counts['direct_pairs'] = pairs = dict(held_out=0, separated=0, controller_only=0, airpods_only=0)
    local, peer = (center([p[axis] for p in training])[0] for axis in (3, 4))
    # Allow for quantization and native read latency in both fit and test.
    half_window = max(s[3] if len(s) > 3 else 0 for s in samples)
    native_error = 2 * (TICK_US + half_window)
    peer_error = native_error + 2 * OFFSET_US

    def vote(target, *observations):
        target['held_out'] += 1
        controller_only = airpods_only = True
        for p in observations:
            a, b = delta(p[3] - local), delta(p[4] - peer)
            # Native timing is common to both predictions. Both members
            # of a direct pair must separate and favor the same clock.
            if abs(delta(a - b)) <= HIT_US + 2 * OFFSET_US:
                return
            controller_only &= abs(a) + native_error <= HIT_US and abs(b) - peer_error > HIT_US
            airpods_only &= abs(b) + peer_error <= HIT_US and abs(a) - native_error > HIT_US
        target['separated'] += 1
        target['controller_only'] += controller_only
        target['airpods_only'] += airpods_only

    previous = None
    for p in points:
        if previous is None or p[0] - previous[0] > CYCLE + HIT_US:
            # The tail of a training burst is never a new trial.
            trained = p[0] <= training[-1][0]
            counted = paired = False
        if p[1] <= 55000:
            if not counted:
                counted = True
                if trained:
                    counts['training'] += 1
                else:
                    vote(counts, p)
            elif not trained and not paired and previous[1] <= 55000 and direct(previous, p, serials):
                paired = True
                vote(pairs, previous, p)
        previous = p
    return counts


def compare(gaps, samples, serials=None):
    # Interpolate only between good probes on this active link. A single
    # missed probe is fine. Never project across a long idle period.
    aligned = []
    i = 0
    for end, duration in gaps:
        t = end - duration / 2
        while i + 1 < len(samples) and samples[i + 1][0] < t:
            i += 1
        if i + 1 >= len(samples):
            break
        a, b = samples[i:i+2]
        if t < a[0] or b[0] - a[0] > 85000000:
            continue
        f = (t - a[0]) / (b[0] - a[0])
        aligned.append((end, duration, t, *(t + a[j] + delta(b[j] - a[j]) * f for j in (1, 2))))
    # Preserve the passive count. Only bracketed neighbors can distinguish
    # an 80 ms pattern in the scored data from a slower integer multiple.
    spacing = direct_neighbors(aligned, serials)
    result = dict(gaps=len(gaps), direct_80ms=direct_neighbors(gaps, serials), aligned_direct_80ms=spacing,
                  direct_125ms=direct_neighbors(gaps, serials, 125000),
                  direct_300ms=direct_neighbors(gaps, serials, 300000),
                  excess_over_40ms_us=sum(d - 40000 for _, d in gaps),
                  at_least_90ms=sum(d >= 90000 for _, d in gaps),
                  longest_us=max((d for _, d in gaps), default=0), aligned=len(aligned))
    # Sparse returns can share a phase without ever being a single cycle
    # apart. These descriptive scores use all accepted ends on the Pico clock.
    if len(gaps) >= MIN_BURSTS:
        ends = [end for end, _ in gaps]
        result['end_phase_strength'] = {
            f'{ms}ms': round(center(ends, ms * 1000)[1], 4) for ms in (80, 125, 300)}
    early = [end for end, d in gaps if d <= 55000][:30]
    if early:
        phase, r = center(early)
        result['first_short_ends'] = dict(n=len(early), pico_ms=round(phase / 1000, 3),
                                          strength=round(r, 3))
    if not aligned:
        result['limit'] = 'No gaps bracketed by clock samples'
        return result
    # Even on short runs, save separately comparable phases for a fresh
    # connection where the two native clocks have a different relative phase.
    early = [p for p in aligned if p[1] <= 55000][:30]
    if early:
        result['first_aligned_ends'] = {'n': len(early)}
        for axis, name in enumerate(('pico', 'controller', 'airpods'), 2):
            phase, strength = center([p[axis] + p[1] / 2 for p in early])
            result['first_aligned_ends'][name] = dict(ms=round(phase / 1000, 3),
                                                      strength=round(strength, 3))
    shifts = [p[4]-p[3] for p in aligned]
    span = max(abs(delta(s-shifts[0])) for s in shifts)
    result['relative_motion_ms'] = round(span / 1000, 3)
    result['scores'] = scores = score(aligned)
    if scores:
        result['short_bursts'] = bursts = short_bursts(aligned, samples, early, serials)
        advantage = bursts['controller_only'] - bursts['airpods_only']
        pairs = bursts['direct_pairs']
        direct_advantage = pairs['controller_only'] - pairs['airpods_only']
    if not scores or scores['pico']['short']['total'] < 30 or spacing < 5:
        result['limit'] = 'Too few short gaps or direct 80 ms neighbors'
    elif span < HIT_US:
        result['limit'] = 'Too little relative clock drift to separate the two radios'
    elif min(bursts['training'], bursts['held_out']) < MIN_BURSTS:
        result['limit'] = 'Too few distinct training or held-out short-gap bursts'
    elif bursts['separated'] < MIN_BURSTS:
        result['limit'] = 'Too little separation between fitted phases on held-out bursts'
    elif abs(advantage) < MIN_BURSTS:
        result['limit'] = 'Too few consistent burst hits outside clock timing uncertainty'
    elif pairs['held_out'] < MIN_BURSTS:
        result['limit'] = 'Too few distinct held-out bursts with direct 80 ms short-gap pairs'
    elif pairs['separated'] < MIN_BURSTS:
        result['limit'] = 'Too little clock separation on held-out direct 80 ms pairs'
    elif abs(direct_advantage) < MIN_BURSTS or direct_advantage * advantage < 0:
        result['limit'] = 'Held-out direct 80 ms pairs do not consistently support the same clock'
    return result


class RetryHistory:
    """Only difference two freshly requested samples on one uninterrupted run."""
    def __init__(self):
        self.counts = Counter()
        self.intervals = []
        self.reset()

    def reset(self):
        self.request = self.last = None

    def add(self, row, now, gaps):
        r = row.get('retry')
        if not r:
            self.reset()
            return
        if row.get('retry_requested'):
            if not r['accepted']:
                self.counts['declined'] += 1
                self.reset()
                return
            self.counts['accepted'] += 1
            self.request = (r['sequence'], now)
            return
        if not self.request or r['state'] in (1, 2):
            return
        sequence, queued = self.request
        self.request = None
        if r['state'] != 3 or sequence != r['sequence']:
            self.counts['failed'] += 1
            self.last = None
            return
        sent = now - ((now - r['sent_us']) & MASK)
        reply = now - ((now - r['reply_us']) & MASK)
        if not queued <= sent <= reply <= queued + 1000000:
            self.counts['stale'] += 1
            self.last = None
            return
        self.counts['samples'] += 1
        previous = self.last
        self.last = r, reply
        if previous is None:
            return
        before, start = previous
        if (sequence - before['sequence']) & MASK != 1 or not start < sent <= start + 6000000:
            self.counts['discontinuous'] += 1
            return
        if r['total'] < before['total']:
            self.counts['counter_decreases'] += 1
            return
        # A controller read happens somewhere between command and reply.
        # Only include whole, unflagged gaps inside the guaranteed interval.
        count = (r['start_serial'] - before['end_serial']) & MASK
        if count > 1 + (sent-start)//40000:
            self.counts['discontinuous'] += 1
            return
        covered = []
        for i in range(1, count+1):
            serial = (before['end_serial']+i) & MASK
            gap = gaps.get((row['epoch'], serial))
            if gap is None:
                self.counts['missing_gap'] += 1
                return
            end = sent - ((sent-gap['end_us']) & MASK)
            if (start <= end-gap['duration_us'] and gap['tx'] and not gap['flags']
                    and not gap['errors'] and not gap['flushes']):
                covered.append(serial)
        self.intervals.append(dict(epoch=row['epoch'], previous_reply_us=before['reply_us'],
                                   next_send_us=r['sent_us'], previous_total=before['total'],
                                   total=r['total'], retry_delta=r['total']-before['total'],
                                   covered_gaps=covered))

    def summary(self):
        if not self.counts:
            return {}
        return dict(retry_history=dict(counts=dict(self.counts), intervals=self.intervals))


class DetailHistory:
    """Pair link-local FCED samples with the following global FDCE read."""
    def __init__(self):
        self.counts = Counter()
        self.samples = []
        self.intervals = []
        self.reset()

    def reset(self):
        self.request = self.last = None

    def add(self, row, now, gaps, retries):
        d, r = row.get('detail'), row.get('retry')
        if not d or not r:
            self.reset()
            return
        if row.get('retry_requested'):
            if not (r['accepted'] and d['paired'] and d['requested_us'] == row['snapshot_us']):
                self.counts['declined'] += 1
                self.reset()
                return
            self.request = (r['sequence'], now, row['serial'])
            self.counts['accepted'] += 1
            return
        if self.request is None:
            return  # A passive snapshot can repeat an old, still paired result.
        sequence, queued, serial = self.request
        if (not d['paired'] or sequence != r['sequence'] or d['requested_us'] != (queued & MASK)
                or r['state'] == 4 or d['state'] == 4):
            self.counts['failed'] += 1
            self.reset()
            return
        if d['state'] != 3:
            return  # FCED can be valid one or more snapshots before FDCE.
        self.request = None
        bins = d.get('histogram')
        if not bins or len(bins) != 32 or any(type(x) is not int or not 0 <= x <= 65535 for x in bins):
            self.counts['invalid_histograms'] += 1
            self.last = None
            return
        sent = now - ((now - d['sent_us']) & MASK)
        reply = now - ((now - d['reply_us']) & MASK)
        # RetryHistory already validated this exact FCED request and its timing.
        if (not retries.last or retries.last[0] != r or
                not retries.last[1] <= sent <= reply <= queued + 1000000):
            self.counts['stale'] += 1
            self.last = None
            return
        # The serial marks the most recent >=40 ms gap at each boundary.
        # Require the intervening records to agree with the command ordering.
        marks = [(queued, serial), (now-((now-r['sent_us']) & MASK), r['start_serial']),
                 (retries.last[1], r['end_serial']), (sent, d['start_serial']),
                 (reply, d['end_serial']), (now, row['serial'])]
        for (start, a), (end, b) in zip(marks, marks[1:]):
            n = (b-a) & MASK
            if n > 1 + (end-start)//40000 or any(
                    (g := gaps.get((row['epoch'], (a+i) & MASK))) is None or
                    (g['end_us']-start) & MASK > end-start for i in range(1, n+1)):
                self.counts['serial_mismatch'] += 1
                self.last = None
                return
        self.counts['samples'] += 1
        # ratio and rx_score_raw are FCED gauges. Map age is at USB snapshot time.
        self.samples.append(dict(epoch=row['epoch'], sequence=sequence, snapshot_us=row['snapshot_us'],
                                 retry_total=r['total'], retry_sent_us=r['sent_us'],
                                 retry_reply_us=r['reply_us'], **d))
        previous = self.last
        self.last = (d, sent, reply, r, len(retries.intervals))
        if not previous:
            return
        self.add_interval(previous, retries, row['epoch'], gaps)

    def add_interval(self, previous, retries, epoch, gaps):
        d, sent, reply, r, count = self.last
        sequence = r['sequence']
        before, first_sent, first_reply, old_retry, index = previous
        # A previous run can reuse both wrapped timestamps. Require the
        # corresponding FCED interval to have been added since the last pair.
        interval = retries.intervals[index] if count == index+1 else None
        inner, outer = sent-first_reply, reply-first_sent
        if (not interval or interval['epoch'] != epoch or
                (sequence-old_retry['sequence']) & MASK != 1 or
                interval['previous_reply_us'] != old_retry['reply_us'] or
                interval['next_send_us'] != r['sent_us'] or not 0 < inner <= 6000000):
            self.counts['discontinuous'] += 1
            return
        # Mode 1 reads shared wrapping counters. At most one packet per
        # 625 us slot per direction, allowing two slots for boundary staging.
        # A near-wrap reset can be indistinguishable from normal rollover.
        a, b = before['histogram'], d['histogram']
        null, poll, *tx = [(b[i]-a[i]) & 0xffff for i in (0, 1, *range(10, 20))]
        staged = ((b[22] | b[23] << 16) - (a[22] | a[23] << 16)) & MASK
        limit = outer//625 + 2
        retry_inner = (r['sent_us']-old_retry['reply_us']) & MASK
        retry_outer = (r['reply_us']-old_retry['sent_us']) & MASK
        if (null+poll > limit or sum(tx) > limit or staged > 1024*limit or
                interval['retry_delta'] > retry_outer//625 + 2):
            self.counts['counter_discontinuities'] += 1
            return
        # Only the intersection of the two guaranteed spans can contain a
        # whole gap common to both reads. Never assign all counts to that gap.
        shared = (r['sent_us']-before['reply_us']) & MASK
        if shared > inner or not shared:
            self.counts['discontinuous'] += 1
            return
        covered = []
        for k in interval['covered_gaps']:
            g = gaps[epoch, k]
            elapsed = (g['end_us']-before['reply_us']) & MASK
            if g['duration_us'] <= elapsed <= shared:
                covered.append(k)

        def rate(delta, lower=inner, upper=outer):
            return [delta*1000000/upper, delta*1000000/lower]

        self.intervals.append(dict(
            epoch=epoch, previous_sequence=old_retry['sequence'], sequence=sequence,
            retry_interval_index=index, retry_delta=interval['retry_delta'],
            retry_elapsed_min_us=retry_inner, retry_elapsed_max_us=retry_outer,
            previous_reply_us=before['reply_us'], next_send_us=d['sent_us'],
            elapsed_min_us=inner, elapsed_max_us=outer, shared_end_us=r['sent_us'], covered_gaps=covered,
            null_delta=null, poll_delta=poll, tx_delta=sum(tx), tx_bin_deltas=tx,
            staged_bytes_delta=staged, per_second_bounds=dict(
                retry=rate(interval['retry_delta'], retry_inner, retry_outer),
                null=rate(null), poll=rate(poll), tx=rate(sum(tx)),
                tx_bins=[rate(x) for x in tx], staged_bytes=rate(staged))))

    def summary(self):
        if not self.counts:
            return {}
        return dict(detail_history=dict(counts=dict(self.counts), histogram_scope='global',
                                        tx_bin_indices=list(range(10, 20)),
                                        samples=self.samples, intervals=self.intervals))


def analyze(rows, waits=None):
    counts = Counter()
    history = ReturnHistory()
    retries = RetryHistory()
    details = DetailHistory()
    service = Counter()
    channel_reads = Counter()
    channel_samples = []
    notable = []
    runs = []
    previous = last_key = None

    def reset_probes():
        retries.reset()
        details.reset()

    for row in rows:
        history.add(row)
        if 'channel_read' in row:
            channel_reads[row['channel_read']] += 1
            sample = row.get('channel_snapshot')
            if (sample and sample['status'] == 'ok' and sample['epoch'] == row.get('epoch')
                    and row.get('eligible') and not row.get('busy')):
                # The banks clear independently of the USB sampling interval.
                # Report each snapshot separately. A difference is not a retry count.
                mask = int.from_bytes(bytes.fromhex(sample['afh_map']), 'little') if sample['afh_mode'] == 1 else None
                summary = dict(
                    epoch=sample['epoch'], start_us=sample['start_us'], duration_us=sample['duration_us'],
                    gap_serial=sample['gap_serial'], classification_pass=sample['classification_pass'],
                    map_age_ms=sample['map_age_ms'],
                    excluded=None if mask is None else [i for i in range(79) if not (mask >> i & 1)])
                if 'group' in sample:
                    summary['group'] = sample['group']
                if 'mark' in sample:
                    summary['marked'] = [i for i, v in enumerate(sample['mark']) if v]
                    summary['held'] = [i for i, v in enumerate(sample['hold']) if v]
                if 'rx_b' in sample:
                    summary['rx_b_bins'] = {i: v for i, v in enumerate(sample['rx_b']) if v}
                    summary['rx_m_bins'] = {i: v for i, v in enumerate(sample['rx_m']) if v}
                channel_samples.append(summary)
        counts['reads'] += 1
        if row.get('busy') or not row['eligible']:
            reason = 'busy' if row.get('busy') else 'inactive'
            counts['device_timeout' if row.get('device_timeout') else reason] += 1
            previous = None
            reset_probes()
            continue
        key = (row['epoch'], row['priority'], row['priority_build'])
        step = (row['snapshot_us'] - previous['snapshot_us']) & MASK if previous else 0
        if previous and key == last_key and not step and row['serial'] == previous['serial']:
            continue
        if not previous or key != last_key or not 0 < step <= 3000000:
            reset_probes()
            samples, gaps = [], []
            runs.append((key, samples, gaps))
            now = base = row['snapshot_us']
            requested_at = None
        else:
            now += step
            advance = (row['serial']-previous['serial']) & MASK
            if advance > len(row['gaps']):
                counts['overwritten'] += advance - len(row['gaps'])
                # Break adjacency and fitting at a hole in the timeline.
                reset_probes()
                samples, gaps = [], []
                runs.append((key, samples, gaps))
                base = now
                requested_at = None
            elif advance:
                for i, g in enumerate(row['gaps'][-advance:], 1):
                    end = now - ((now - g['end_us']) & MASK)
                    duration = g['duration_us']
                    # The link may have changed mode and returned to Active
                    # between two USB reads. Never fit a clock across that edge.
                    if g['flags'] & 4:
                        reset_probes()
                        counts['interruptions'] += 1
                        samples, gaps = [], []
                        runs.append((key, samples, gaps))
                        base = max(base, end)
                        requested_at = None
                    # Keep long overlaps visible even though they cannot be
                    # used to infer which clock the gap follows.
                    if g['flags'] & 1:
                        counts['probe_overlaps'] += 1
                        counts['probe_overlaps_90ms'] += duration >= 90000
                        counts['longest_probe_overlap_us'] = max(counts['longest_probe_overlap_us'], duration)
                    if 'service' in g and end > now-step and end-duration >= base:
                        s = g['service']
                        service['gaps'] += 1
                        service['with_advertising'] += bool(s['advertising_events'])
                        service.update(s['commands'])
                        if duration >= 90000 or s['stop_age_us'] is not None or s['reply_age_us'] is not None:
                            notable.append(dict(epoch=row['epoch'], serial=(previous['serial']+i) & MASK,
                                                end_us=g['end_us'], duration_us=duration, scan=g['scan'],
                                                flags=g['flags'], errors=g['errors'], flushes=g['flushes'], **s))
                    if (end <= now-step or end-duration < base or g['flags'] or g['errors']
                            or not g['tx'] or g['scan'] == 255):
                        counts['excluded'] += 1
                        continue
                    gaps.append((end, duration, g['scan'], (previous['serial'] + i) & MASK))
                    counts['peer_rx_during_gap'] += bool(g['rx'])
                    counts['flushes_during_gap'] += g['flushes']
                    counts['max_poll_us'] = max(counts['max_poll_us'], g['max_poll_us'])
        retries.add(row, now, history.gaps)
        details.add(row, now, history.gaps, retries)
        if row['state'] == 7 and (not previous or previous['state'] != 7):
            counts['failed_clock_samples'] += 1
        # State 6 persists across timer wraps and rejected requests. Only
        # state 1 on an explicit request proves a new probe was accepted.
        if row.get('requested') and row['state'] == 1:
            requested_at = now
        elif row['state'] == 6 and requested_at is not None:
            sample = clock(row, now, requested_at)
            if sample:
                samples.append(sample)
            requested_at = None
        elif row['state'] in (0, 7):
            requested_at = None
        previous, last_key = row, key
    extras = dict(radio_service=dict(counts=dict(service), notable=notable)) if service else {}
    if channel_reads:
        extras['channel_history'] = dict(counts=dict(channel_reads), samples=channel_samples)
    if waits is not None:
        extras['send_waits'] = history.match_waits(waits, retries.intervals)
    return dict(counts=dict(counts), **history.summary(), **retries.summary(), **details.summary(), **extras, runs=[
        dict(epoch=key[0], priority=key[1], priority_build=key[2], samples=len(samples),
             max_native_half_window_us=max((x[3] for x in samples), default=None),
             scans={str(scan): compare([(end, d) for end, d, state, _ in gaps if state == scan],
                                       samples, {end: serial for end, _, _, serial in gaps})
                    for scan in sorted({g[2] for g in gaps})})
        for key, samples, gaps in runs if samples or gaps])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture')
    parser.add_argument('--waits', help='One audio_diagnostics.py --radio-study snapshot from this run')
    args = parser.parse_args()
    waits = None
    if args.waits:
        with open(args.waits, encoding='utf-8-sig') as source:
            waits = json.load(source)
    with open(args.capture, encoding='utf-8-sig') as source:
        print(json.dumps(analyze((json.loads(line) for line in source), waits), indent=2))
