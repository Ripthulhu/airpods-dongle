# SPDX-License-Identifier: GPL-3.0-only
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
try:
    import radio_timing as radio
    import analyze_radio_timing as timing
finally:
    sys.path.pop(0)


def snapshot(now=0, serial=0, **changes):
    data = struct.pack('<4B3I4B2H5I4B', 1, 28, 0, 1, 1, now & timing.MASK, serial, 0, 1, 0, 0,
                       0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0)
    return dict(radio.decode(data), **changes)


PROBE_US = 37656000  # 72 collector polls at 523 ms


def probes(ppm, count=16):
    rows = []
    for i in range(count):
        now = i * PROBE_US
        native = round(now / 312.5) * 312.5 - now
        offset = round(now * ppm * 1e-6 / 1250) * 1250
        rows.append((now, native % 80000, (native + offset) % 80000, 200))
    return rows


class RadioTimingTest(unittest.TestCase):
    @staticmethod
    def channel_reply(state=0, epoch=1, selector=13, cost=82):
        body = bytearray(474)
        body[79+41] = 4
        body[158+78] = 1
        body[237+38] = 190
        body[316+42] = 1
        body[395+26] = 15
        mask = ((1 << 79) - 1) ^ (1 << 42)
        if selector == 14:
            body = body[:237]
        elif selector == 15:
            body = body[237:]
        header = struct.pack('<4B5IH10s', 1 if selector == 13 else 2, state, 1, 1, epoch, 0xfffffff0,
                             0 if state in (1, 2, 3) else cost, 158, 7600, 7, mask.to_bytes(10, 'little'))
        return header if state else header + body

    def test_channel_snapshot_has_six_separate_banks_and_no_deltas(self):
        data = self.channel_reply()
        self.assertEqual(len(data), 510)
        sample = radio.decode_channels(data)
        self.assertEqual(sample['survey_raw'][38], -66)
        self.assertEqual(sample['classification_pass'], 7)
        first = snapshot(channel_snapshot=sample, channel_read='ok')
        summary = timing.analyze([first, dict(first, epoch=2)])['channel_history']
        row, = summary['samples']
        self.assertEqual((row['excluded'], row['held'], row['marked']), ([42], [26], [42]))
        self.assertEqual((row['rx_b_bins'], row['rx_m_bins']), ({41: 4}, {78: 1}))
        for state in range(1, 9):
            self.assertNotIn('rx_g', radio.decode_channels(self.channel_reply(state)))
        for bad in (data[:-1], data+b'x', data[:1]+b'\x02'+data[2:], self.channel_reply(9),
                    data[:35]+b'\x80'+data[36:], data[:36]+b'\xfe'+data[37:]):
            with self.assertRaises(ValueError):
                radio.decode_channels(bad)

    def test_channel_group_version_size_and_value_boundaries(self):
        for selector, group in ((14, 'rx'), (15, 'survey')):
            data = self.channel_reply(selector=selector, cost=499)
            self.assertEqual(len(data), 273)
            sample = radio.decode_channels(data, selector)
            self.assertEqual((sample['group'], sample['duration_us']), (group, 499))
            for state in range(1, 9):
                reply = self.channel_reply(state, selector=selector)
                self.assertEqual(len(reply), 36)
                error = radio.decode_channels(reply, selector)
                self.assertEqual((error['group'], error['status']), (group, radio.CHANNEL_STATUS[state]))
                self.assertTrue(set(error).isdisjoint(radio.CHANNEL_BANKS))
                with self.assertRaises(ValueError):
                    radio.decode_channels(reply, 13)
            for bad in (data[:-1], data+b'x', data[:36], b'\x01'+data[1:],
                        self.channel_reply(2), self.channel_reply(2, selector=selector)+b'x',
                        self.channel_reply(selector=selector, cost=500)):
                with self.assertRaises(ValueError):
                    radio.decode_channels(bad, selector)
        with self.assertRaises(ValueError):
            radio.decode_channels(self.channel_reply(), 16)
        rx = bytearray(self.channel_reply(selector=14))
        for i, limit in ((36, 253), (36+79, 254), (36+2*79+78, 254)):
            rx[i] = limit+1
            with self.assertRaises(ValueError):
                radio.decode_channels(rx, 14)
            rx[i] = limit
            radio.decode_channels(rx, 14)
        survey = bytearray(self.channel_reply(selector=15))
        survey[36:39] = bytes([128, 127, 255])
        self.assertEqual(radio.decode_channels(survey, 15)['survey_raw'][:3], [-128, 127, -1])

    def capture_channels(self, replies, reply_delay=0., **options):
        now, requests = 0., []

        def wait(seconds):
            nonlocal now
            now += seconds

        def request(device, payload, generation):
            if payload == bytes([11, 6]):
                return struct.pack('<4B3I4B2H5I4B', 1, 28, 0, 1, 1, int(1e6*now), 0,
                                   0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0)
            self.assertEqual(payload[0], 11)
            requests.append((now, payload[1]))
            wait(reply_delay)
            reply = replies[len(requests)-1]
            if isinstance(reply, Exception):
                raise reply
            return self.channel_reply(reply, selector=payload[1])

        with patch.object(radio, 'typed_request', request), \
                patch.object(radio, 'connection_generation', return_value=3), \
                patch.object(radio.time, 'monotonic', lambda: now), patch.object(radio.time, 'sleep', wait):
            rows = list(radio.capture(None, 20, False, **options))
        return rows, requests

    def test_channel_request_exclusivity_cooldown_and_stop_on_error(self):
        for flag in ('channels', 'channel_groups'):
            for option in ('detail', 'retries', 'events', 'clocks'):
                with self.assertRaises(ValueError):
                    list(radio.capture(None, 8, **{'clocks': False, flag: True, option: True}))
        with self.assertRaises(ValueError):
            list(radio.capture(None, 8, False, channels=True, channel_groups=True))
        rows, requests = self.capture_channels((2, 0, 5), channels=True)
        self.assertEqual([x['channel_read'] for x in rows if 'channel_read' in x], ['busy', 'ok', 'io_error'])
        self.assertEqual([s for _, s in requests], [13, 13, 13])
        self.assertGreaterEqual(requests[0][0], 2.)
        self.assertGreaterEqual(requests[2][0]-requests[1][0], 3.)
        self.assertEqual(len(timing.analyze(rows)['channel_history']['samples']), 1)

    def test_channel_groups_wait_after_usb_delay_and_retry_same_missing_group(self):
        _, requests = self.capture_channels((0, 2, 0, 6), reply_delay=1.6, channel_groups=True)
        self.assertEqual([s for _, s in requests], [14, 15, 15, 14])
        for i in (0, 2):
            self.assertGreaterEqual(requests[i+1][0] - requests[i][0], 1.6 + 3.)
        self.assertGreaterEqual(requests[2][0] - requests[1][0], 1.6 + .5)

    def test_channel_groups_alternate_without_joining_and_stop_after_slow(self):
        rows, requests = self.capture_channels((0, 0, 6), channel_groups=True)
        self.assertEqual([s for _, s in requests], [14, 15, 14])
        self.assertGreaterEqual(requests[0][0], 2.)
        self.assertTrue(all(b[0]-a[0] >= 3 for a, b in zip(requests, requests[1:])))
        self.assertEqual([x['channel_read'] for x in rows if 'channel_read' in x], ['ok', 'ok', 'slow'])
        rx, survey, slow = [row['channel_snapshot'] for row in rows if 'channel_snapshot' in row]
        self.assertEqual([s['group'] for s in (rx, survey, slow)], ['rx', 'survey', 'rx'])
        self.assertNotIn('survey_raw', rx)
        self.assertNotIn('rx_g', survey)
        self.assertEqual(survey['survey_raw'][38], -66)
        # Both snapshots deliberately share the same epoch, timer, serial and pass.
        history = timing.analyze(rows)['channel_history']
        self.assertEqual(history['counts'], {'ok': 2, 'slow': 1})
        a, b = history['samples']
        self.assertEqual((a['group'], a['rx_b_bins'], a['rx_m_bins']), ('rx', {41: 4}, {78: 1}))
        self.assertEqual((b['group'], b['held'], b['marked']), ('survey', [26], [42]))
        self.assertTrue(set(a).isdisjoint(('held', 'marked')))
        self.assertTrue(set(b).isdisjoint(('rx_b_bins', 'rx_m_bins')))
        rows, requests = self.capture_channels((radio.RequestRejected(5),), channel_groups=True)
        self.assertEqual([s for _, s in requests], [14])
        self.assertEqual([x['channel_read'] for x in rows if 'channel_read' in x], ['usb_timeout'])

    def test_service_fields_age_markers_and_skip_retained_history(self):
        header = radio.HEADER.pack(1, 28, 1, 1, 1, 10000, 1, 0, 1, 0, 0, *([0]*11))
        gap = radio.GAP.pack(4100, 44100, 100, 0xffffffff, 1500, 0, 4, 0, 3, 2, 255, 0, 0, 0)
        markers = radio.SERVICE.pack(0, 600, 0xffffffff-9999, 13, 2, 0, 1)
        sample = radio.RETRY.pack(1, 3, 0, 0, 8, 0xfffffffe, 100, 4, 1, 1)
        data = header + gap + markers + sample
        decoded = radio.decode_service(data)
        report = timing.analyze([snapshot(-50000, priority_build=0), decoded])
        s, = report['radio_service']['notable']
        self.assertEqual(s['commands'], ['scan_stop', 'rssi', 'afh'])
        self.assertEqual((s['stop_age_us'], s['reply_age_us'], s['last_advertising_age_us']),
                         (4100, 3500, 14100))
        self.assertNotIn('retry_history', report)
        self.assertNotIn('radio_service', timing.analyze([decoded]))
        for bad in (data[:-1], data+b'x', header+gap+radio.SERVICE.pack(4101, 0, 0, 1, 0, 0, 0)+sample,
                    header+gap+markers+radio.RETRY.pack(1, 3, 0, 1, 1, 10, 12, 1, 1, 1),
                    header+gap+markers+radio.RETRY.pack(1, 3, 0, 0, 1, 10, 9, 1, 1, 1)):
            with self.assertRaises(ValueError):
                radio.decode_service(bad)

    def test_retry_samples_require_a_fresh_uninterrupted_pair(self):
        def sample(t, seq, total, serial, **changes):
            requested = total is None
            r = dict(sequence=seq, state=1 if requested else 3, accepted=requested,
                     total=total or 0, sent_us=(t-2000) & timing.MASK, reply_us=(t-1000) & timing.MASK,
                     start_serial=serial, end_serial=serial)
            return snapshot(t, serial=serial, retry_requested=requested, retry=r, **changes)

        gap = dict(end_us=99000, duration_us=90000, flags=0, errors=0, tx=8,
                   scan=255, rx=0, flushes=0, max_poll_us=100)
        rows = [sample(-4000, 1, None, timing.MASK), sample(0, 1, 7, timing.MASK),
                sample(100000, 1, 7, 0, gaps=[gap]), sample(2200000, 2, None, 0),
                sample(2300000, 2, 11, 0), sample(2400000, 2, 11, 0)]
        actual = timing.analyze(rows)['retry_history']
        self.assertEqual(actual['counts'], dict(samples=2, accepted=2))
        pair, = actual['intervals']
        self.assertEqual((pair['retry_delta'], pair['covered_gaps']), (4, [0]))
        for change in (dict(epoch=2), dict(eligible=0), dict(busy=True), dict(serial=1),
                       dict(gaps=[dict(gap, flags=4)])):
            interrupted = rows.copy()
            interrupted[2] = dict(rows[2], **change)
            self.assertFalse(timing.analyze(interrupted)['retry_history']['intervals'])
        rows[2] = dict(rows[2], gaps=[dict(gap, flags=1)])
        self.assertEqual(timing.analyze(rows)['retry_history']['intervals'][0]['covered_gaps'], [])
        rows[4] = sample(2300000, 2, 1, 0)
        self.assertEqual(timing.analyze(rows)['retry_history']['counts']['counter_decreases'], 1)
        rows[4]['retry']['sent_us'] = 1
        self.assertEqual(timing.analyze(rows)['retry_history']['counts']['stale'], 1)

    def test_passive_service_never_sends_and_failed_sample_stops_polling(self):
        for enabled in (False, True):
            now, requested = 0., []

            def wait(seconds):
                nonlocal now
                now += seconds

            def request(device, payload, generation):
                self.assertIn(payload[1], (9, 10))
                ask = payload[1] == 10
                if ask:
                    requested.append(now)
                return snapshot(int(1e6*now), retry=dict(accepted=ask, state=1 if ask else 4, sequence=2))

            with patch.object(radio, 'typed_request', request), patch.object(radio, 'decode_service', lambda x: x), \
                    patch.object(radio, 'connection_generation', return_value=3), \
                    patch.object(radio.time, 'monotonic', lambda: now), patch.object(radio.time, 'sleep', wait):
                rows = list(radio.capture(None, 12, False, retries=enabled, events=not enabled))
            self.assertEqual(len(requested), int(enabled))
            self.assertFalse(any(row['requested'] for row in rows))
            if enabled:
                self.assertGreaterEqual(requested[0], 2)
                self.assertEqual(timing.analyze(rows)['retry_history']['counts']['failed'], 1)
        with self.assertRaises(ValueError):
            next(radio.capture(None, 10, True, retries=True))

    def test_wire_and_exclusions(self):
        header = bytearray(struct.pack('<4B3I4B2H5I4B', 1, 28, 1, 1, 1, 90000, 1, 0, 1,
                                       0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0))
        data = header + struct.pack('<4I2H8B', 70000, 42000, 350, 22000, 1400, 0, 4, 2, 0, 2, 0, 0, 0, 0)
        row = radio.decode(data)
        for index, value in ((1, 27), (2, 15), (3, 0xff), (19, 1), (44, 8), (73, 8)):
            bad = data.copy()
            bad[index] = value
            with self.assertRaises(ValueError):
                radio.decode(bad)
        with self.assertRaises(ValueError):
            radio.decode(data[:-1])
        for flags in (1, 2, 4):
            data[73] = flags
            self.assertFalse(timing.analyze([snapshot(), radio.decode(data)])['runs'])
        for key, value in (('epoch', 2), ('priority', 0), ('eligible', 0)):
            self.assertFalse(timing.analyze([snapshot(), dict(row, **{key: value})])['runs'])
        lost = timing.analyze([snapshot(), dict(row, serial=3)])
        self.assertEqual(lost['counts']['overwritten'], 2)
        self.assertFalse(lost['runs'])
        report = timing.analyze([snapshot(), row, dict(row, snapshot_us=110000)])
        self.assertEqual(report['runs'][0]['scans']['0']['gaps'], 1)
        self.assertEqual(report['counts']['peer_rx_during_gap'], 1)
        self.assertEqual(report['counts']['max_poll_us'], 350)

    def test_interruption_between_snapshots_breaks_clock_fit_and_adjacency(self):
        gap = dict(end_us=50000, duration_us=40000, flags=0, errors=0, tx=2,
                   scan=0, rx=1, flushes=0, max_poll_us=100)
        # All three intervals arrive in one read. Both headers show Active.
        gaps = [gap, dict(gap, end_us=90000, flags=4), dict(gap, end_us=130000)]
        rows = [snapshot(), snapshot(150000, serial=3, gaps=gaps)]
        result = timing.analyze(rows)
        self.assertEqual(result['counts']['interruptions'], 1)
        self.assertEqual([run['scans']['0']['gaps'] for run in result['runs']], [1, 1])
        self.assertTrue(all(not run['scans']['0']['direct_80ms'] for run in result['runs']))

    def test_probe_overlap_preserves_duration_without_scoring_it(self):
        gap = dict(end_us=100000, duration_us=90000, flags=1, errors=0, tx=2,
                   scan=0, rx=1, flushes=0, max_poll_us=100)
        row = snapshot(110000, serial=1, gaps=[gap])
        result = timing.analyze([snapshot(), row, dict(row, snapshot_us=200000)])
        self.assertFalse(result['runs'])
        self.assertEqual(result['counts']['probe_overlaps'], 1)
        self.assertEqual(result['counts']['probe_overlaps_90ms'], 1)
        self.assertEqual(result['counts']['longest_probe_overlap_us'], 90000)

    def test_timer_wrap_and_stale_measurement(self):
        clock = dict(state=6, start_us=2**32-400, native_at_us=400,
                     request_us=500, reply_us=3000, ticks=16, offset=32767)
        origin = 2**32
        a = timing.clock(clock, origin+4000)
        self.assertEqual(a[0], origin)
        self.assertEqual(timing.delta(a[2]-a[1]), -1250)
        self.assertEqual(a[3], 400)
        self.assertIsNone(timing.clock(clock, origin+3000000))
        self.assertIsNone(timing.clock(dict(clock, request_us=100), origin+4000))
        rows = [snapshot(origin-500, requested=True, state=1), snapshot(origin+4000, **clock),
                snapshot(origin+600000, **clock)]
        self.assertEqual(timing.analyze(rows)['runs'][0]['samples'], 1)
        self.assertFalse(timing.analyze(rows[1:])['runs'])
        gap = dict(end_us=640000, duration_us=40000, flags=0, errors=0, tx=2,
                   scan=0, rx=1, flushes=0, max_poll_us=100)
        after = snapshot(origin+700000, serial=1, gaps=[gap])
        runs = timing.analyze([*rows, rows[-1], after])['runs']
        self.assertEqual(len(runs), 1)
        self.assertEqual(runs[0]['scans']['0']['gaps'], 1)

    def test_cached_clock_cannot_reappear_after_a_full_timer_period(self):
        # A cached reply from 2**32 us ago looks fresh once the timer catches up.
        cached = dict(state=6, start_us=1000000, native_at_us=1001000, request_us=1001100,
                      reply_us=1004000, ticks=12345, offset=50)
        gap = dict(end_us=1200000, duration_us=40000, flags=0, errors=0, tx=2,
                   scan=0, rx=1, flushes=0, max_poll_us=100)
        reply = snapshot(1301000, serial=1, gaps=[gap], **cached)
        for first in (snapshot(800000, requested=False, **cached),
                      snapshot(800000, requested=True, **cached),  # cooldown denied the request
                      snapshot(800000, state=1)):  # older capture lacks request provenance
            run, = timing.analyze([first, reply])['runs']
            self.assertEqual(run['samples'], 0)
            self.assertEqual(run['scans']['0']['gaps'], 1)

        asked = snapshot(800000, state=1, requested=True)
        waiting = snapshot(1002000, state=5, requested=False)
        run, = timing.analyze([asked, waiting, reply])['runs']
        self.assertEqual(run['samples'], 1)
        for request_us in (0, 1000001):  # reply past deadline, or probe predates request
            run, = timing.analyze([snapshot(request_us, state=1, requested=True), reply])['runs']
            self.assertEqual(run['samples'], 0)
        for interruption in (snapshot(900000, state=7), {'busy': True},
                             snapshot(900000, serial=1)):  # missed history
            self.assertFalse(any(run['samples'] for run in
                                 timing.analyze([asked, interruption, reply])['runs']))

    def test_unbracketed_neighbors_cannot_validate_a_harmonic(self):
        burst = [(20000+80000*i, 40000) for i in range(6)]
        harmonic = [(40020000+1280000*i, 40000) for i in range(400)]
        samples = [(40000000*i, 0, 1250*i) for i in range(1, 15)]
        result = timing.compare(burst + harmonic, samples)
        self.assertEqual(result['direct_80ms'], 5)
        self.assertEqual(result['aligned'], len(harmonic))
        self.assertGreater(result['relative_motion_ms'], 10)
        self.assertIn('limit', result)
        self.assertEqual(result['aligned_direct_80ms'], 0)

    def test_intervening_gap_prevents_false_neighbors_even_at_serial_wrap(self):
        gap = dict(end_us=50000, duration_us=40000, flags=0, errors=0, tx=2,
                   scan=0, rx=1, flushes=0, max_poll_us=100)
        first = snapshot(serial=timing.MASK-1)
        for change in (dict(flags=1), dict(scan=1), dict(errors=1), dict(tx=0)):
            gaps = [gap, dict(gap, end_us=90000, **change), dict(gap, end_us=130000)]
            run, = timing.analyze([first, snapshot(150000, serial=1, gaps=gaps)])['runs']
            self.assertEqual(run['scans']['0']['gaps'], 2)
            self.assertEqual(run['scans']['0']['direct_80ms'], 0)
        gaps = [gap, dict(gap, end_us=130000)]
        run, = timing.analyze([first, snapshot(150000, serial=0, gaps=gaps)])['runs']
        self.assertEqual(run['scans']['0']['direct_80ms'], 1)

    def test_one_train_cannot_validate_a_later_1280ms_harmonic(self):
        samples = [(i*38000000, 0, 1250*i, 200) for i in range(17)]
        # Five direct neighbors in one cluster. Every later observation
        # lies on the same phase of the much slower schedule.
        for start in (0, 400):
            gaps = [(101000 + 1280000*i, 42000) for i in range(460)]
            gaps.extend((gaps[start][0] + 80000*j, 42000) for j in range(1, 6))
            result = timing.compare(sorted(gaps), samples)
            self.assertEqual(result['aligned_direct_80ms'], 5)
            self.assertEqual(result['scores']['controller']['short']['within_10ms'], 435)
            self.assertGreater(result['short_bursts']['controller_only'], 100)
            self.assertIn('direct', result['limit'])
            self.assertEqual(result['short_bursts']['direct_pairs']['held_out'], int(start > 0))

    def test_harmonic_votes_cannot_substitute_for_separated_direct_pairs(self):
        samples = [(i*38000000, 0, 1250*i, 200) for i in range(17)]
        base = [(101000 + 1280000*i, 42000) for i in range(460)]
        # Six distinct pairs immediately after training, before the clock
        # predictions diverge. Later, only the 1.28 s observations vote.
        for start in (40, 400):
            gaps = sorted(base + [(t + 80000, d) for t, d in base[start:start+6]])
            result = timing.compare(gaps, samples)
            pairs = result['short_bursts']['direct_pairs']
            self.assertEqual(pairs['held_out'], 6)
            if start == 40:
                self.assertEqual(pairs['separated'], 0)
                self.assertIn('direct', result['limit'])
            else:
                self.assertEqual(pairs['controller_only'], 6)
                self.assertNotIn('limit', result)

    def test_direct_pairs_need_two_clear_hits_and_the_same_winner(self):
        samples = [(i*38000000, 0, 1250*i, 200) for i in range(17)]
        for shift, spacing in ((0, 90000), (-17000, 80000)):
            gaps = []
            for i in range(460):
                t = 101000 + 1280000*i
                if 400 <= i < 406:
                    # The second member is at the uncertainty boundary, or
                    # both favor the peer while many isolated hits favor local.
                    gaps.extend([(t + shift, 42000), (t + shift + spacing, 42000)])
                else:
                    gaps.append((t, 42000))
            result = timing.compare(gaps, samples)
            bursts = result['short_bursts']
            self.assertGreater(bursts['controller_only'], 100)
            pairs = bursts['direct_pairs']
            self.assertEqual(pairs['separated'], 6)
            self.assertEqual(pairs['controller_only'], 0)
            self.assertEqual(pairs['airpods_only'], 6 if shift else 0)
            self.assertIn('direct', result['limit'])

    def test_two_unrelated_bursts_can_give_perfect_gap_scores(self):
        # Sweep the second burst through the full cycle. A single held-out
        # burst can produce a 30-0 score for either radio by chance.
        first = [(12021000 + j*80000, 42000) for j in range(30)]
        winners = set()
        for phase in range(0, 80000, 1000):
            second = [(end + 14*PROBE_US + phase, d) for end, d in first]
            result = timing.compare(first + second, probes(40))
            self.assertIn('bursts', result['limit'])
            self.assertEqual(result['short_bursts']['training'], 1)
            self.assertEqual(result['short_bursts']['held_out'], 1)
            winners.add(tuple(result['scores'][name]['short']['within_10ms']
                              for name in ('controller', 'airpods')))
        self.assertIn((30, 0), winners)
        self.assertIn((0, 30), winners)

    def test_total_drift_can_exaggerate_held_out_separation(self):
        gaps = [((i*PROBE_US // 80000 + j)*80000 + 12021000, 42000)
                for i in range(15) for j in range(4)]
        result = timing.compare(gaps, probes(24))
        self.assertGreater(result['relative_motion_ms'], 12)
        for name in ('controller', 'airpods'):
            self.assertEqual(result['scores'][name]['short']['within_10ms'], 30)
        self.assertEqual(result['short_bursts']['separated'], 0)
        self.assertIn('separation', result['limit'])

    def test_repeated_phase_with_jitter_and_a_missed_probe(self):
        samples = probes(32, 24)
        del samples[14]
        for source, other in (('controller', 'airpods'), ('airpods', 'controller')):
            gaps = []
            for i in range(23):
                base = i*PROBE_US // 80000 * 80000 + 12000000
                phase = -round(base * 32e-6) if source == 'airpods' else 0
                for j, jitter in enumerate((1500, -2200, 2400, -1700)):
                    gaps.append((base + phase + j*80000 + jitter + 21000, 42000))
            result = timing.compare(gaps, samples)
            self.assertNotIn('limit', result)
            bursts = result['short_bursts']
            # The 30th short gap splits burst eight. Its tail cannot vote again.
            self.assertEqual((bursts['training'], bursts['held_out']), (8, 15))
            self.assertEqual(bursts['direct_pairs']['held_out'], 15)
            self.assertGreaterEqual(bursts['direct_pairs'][source + '_only'], 5)
            self.assertGreaterEqual(bursts[source + '_only'], 5)
            self.assertEqual(bursts[other + '_only'], 0)

    def test_offset_wrap_drift_and_negative_controls(self):
        # Four gaps per 40 s, with a 25 ms phase change over 800 seconds.
        samples = [(i*40000000, 0, (75000+1250*i) % 80000) for i in range(21)]
        central, remote = [], []
        for i in range(20):
            for j in range(4):
                t = i*40000000 + 20000 + j*80000
                central.append((t, 40000))
                remote.append((t + 5000-1250*i, 40000))
        for gaps, winner, other in ((central, 'controller', 'airpods'), (remote, 'airpods', 'controller')):
            result = timing.compare(gaps, samples)
            self.assertNotIn('limit', result)
            self.assertEqual(result['scores'][winner]['short']['within_10ms'], 50)
            self.assertLess(result['scores'][other]['short']['within_10ms'], 30)
        # A 4 ms native read window makes several apparent peer misses
        # indistinguishable from hits without changing the raw scores.
        uncertain = timing.compare(central, [(*sample, 2000) for sample in samples])
        self.assertIn('uncertainty', uncertain['limit'])
        self.assertEqual(uncertain['scores'], timing.compare(central, samples)['scores'])
        constant = [(t, 0, 35000) for t, _, _ in samples]
        self.assertIn('drift', timing.compare(central, constant)['limit'])
        first = timing.compare(central, constant)['first_aligned_ends']
        self.assertEqual(first['controller']['ms'], 20)
        self.assertEqual(first['airpods']['ms'], 55)
        harmonic = [(20000+1280000*i, 40000) for i in range(120)]
        self.assertEqual(timing.compare(harmonic, samples)['direct_80ms'], 0)
        self.assertIn('limit', timing.compare(harmonic, samples))
        self.assertEqual(timing.compare(central, samples[::3])['aligned'], 0)

    def test_sparse_125ms_phase_and_actual_300ms_neighbors(self):
        sparse = [(41000 + n * 125000, 42500) for n in (0, 25, 108, 145, 170, 225)]
        score = timing.compare(sparse, [])
        self.assertEqual(score['end_phase_strength']['125ms'], 1.0)
        self.assertEqual(score['direct_125ms'], 0)
        self.assertEqual(score['excess_over_40ms_us'], 15000)
        mixed = [(100000, 42000), (225000, 40000), (525000, 50000), (825000, 60000)]
        serials = dict(zip((p[0] for p in mixed), (timing.MASK, 0, 1, 3)))
        score = timing.compare(mixed, [], serials)
        self.assertEqual(score['direct_125ms'], 1)
        self.assertEqual(score['direct_300ms'], 1)
        self.assertNotIn('end_phase_strength', score)

    def test_explicit_clock_requests_only(self):
        for enabled, active, expected in ((False, 1, 0), (True, 0, 0), (True, 1, 2)):
            calls = []
            class Timer:
                now = 0

                def sleep(self, seconds):
                    self.now += seconds

                def monotonic(self):
                    return self.now

                time = monotonic
            timer = Timer()

            def request(device, payload, generation):
                self.assertIn(payload, (b'\x0b\x06', b'\x0b\x07'))
                if payload[1] == 7:
                    calls.append(timer.now)
                return {'epoch': 1, 'eligible': active}

            with patch.object(radio, 'time', timer), patch.object(radio, 'typed_request', request), \
                    patch.object(radio, 'decode', lambda x: x), patch.object(radio, 'connection_generation'):
                list(radio.capture(None, 42, enabled))
            self.assertEqual(len(calls), expected)
            if calls:
                self.assertGreaterEqual(calls[0], 2)
                self.assertGreaterEqual(calls[1]-calls[0], 37.3)
