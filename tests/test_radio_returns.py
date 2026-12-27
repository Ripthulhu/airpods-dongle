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
    from radio_returns import ReturnHistory, account_writes, decode_returns
finally:
    sys.path.pop(0)


def window(serial=0, size=4, moving=False, flags=0, credits=2):
    data = struct.pack('<3IH6B', serial, 0xfffffff0, 90000, 234, size, 58, 0, 1, 0, int(size == 4))
    data += bytes([1]*size + [0]*(4-size))
    for i in range(size):
        reader = (4072 + 12*i) % 4096
        writer = (reader + 12) % 4096 if moving else 24
        if flags & 4:
            reader = writer = 65535
        data += struct.pack('<2I3H6B', 0xfffed000 if not i else 0, 0xffffff00 if not i else 0,
                            73 if i else 0, reader, writer, credits, 8 - 2*i, 0 if i else 2,
                            flags, int(i == 2), 0 if i else 4)
    return data.ljust(104, b'\0')


def history(*windows, epoch=1, serial=0, events=(), event_serial=0):
    return (struct.pack('<4B4I', 1, 104, len(windows), len(events), epoch, 4000, serial, event_serial)
            + b''.join(windows) + b''.join(events))


def event(status=0):
    return struct.pack('<6I8B', 356, 2800, 128, 80000, 231, 173, 33, status, 0, 0, 1, 6, 2, 0)


def row(*args, **kwargs):
    return dict(eligible=False, credit_history=decode_returns(history(*args, **kwargs)))


class RadioReturnsTest(unittest.TestCase):
    def test_wait_join_requires_unique_epoch_duration_return_and_bus_counts(self):
        wait = dict(last_credit_valid=True, returned=True, closed_before_return=False, link_epoch=7,
                    first_return_us_wrapped=0, credit_gap_us=110702, trigger_to_return_us=8460,
                    wait_ms_at_trigger=20, tx_airpods_acl=8, first_returned_slots=2, tx_consumed_bytes=2784,
                    max_poll_gap_us=10623, free_acl_slots=0, effective_acl_limit=8, airpods_outstanding_acl_packets=8)
        gap = dict(end_us=0, duration_us=110702, tx=8, credits=2, consumed=2784, max_poll_us=10623,
                   flags=0, errors=0, flushes=0, service={'stop_age_us': 500})
        history = ReturnHistory()
        history.add(dict(eligible=True, epoch=7, serial=0, priority_build=0, gaps=[gap]))
        snapshot = dict(records=[wait], variant='ordinary')
        result, = history.match_waits(snapshot, [dict(epoch=7, covered_gaps=[0])])
        self.assertEqual((result['serial'], result['wait_estimate_us'], result['retry_interval_index']), (0, 28460, 0))
        self.assertEqual(result['service'], gap['service'])
        for field in ('link_epoch', 'credit_gap_us', 'tx_airpods_acl', 'max_poll_gap_us', 'first_returned_slots',
                      'first_return_us_wrapped', 'tx_consumed_bytes'):
            other = dict(snapshot, records=[dict(wait, **{field: wait[field]+1})])
            self.assertEqual(history.match_waits(other, [])[0]['state'], 'unmatched')
        self.assertEqual(history.match_waits(dict(snapshot, variant='test_priority'), [])[0]['state'],
                         'unknown_or_mixed_build')
        history.add(dict(eligible=True, epoch=7, serial=1, priority_build=0, gaps=[gap]))
        self.assertEqual(history.match_waits(snapshot, [])[0]['state'], 'ambiguous')
        wait.update(returned=False, trigger_to_return_us=None)
        item, = history.match_waits(snapshot, [])
        self.assertEqual(item['state'], 'incomplete')
        self.assertIsNone(item['wait_estimate_us'])

    def test_write_accounting_joins_across_usb_rows_and_both_wraps(self):
        w, = decode_returns(history(window()))['windows']
        w['serial'] = 0xffffffff
        w['reports'][2]['flushes'] = 0
        w['reports'][0].update(tx=8, first_tx_us=0xffff0000, last_tx_us=0xffff8000)
        a = dict(end_us=w['end_us'], duration_us=90000, flags=0, errors=0, flushes=0,
                 scan=0, tx=8, credits=2)
        h = ReturnHistory()
        h.add(dict(eligible=True, epoch=1, serial=0xfffffffe, gaps=[],
                   credit_history=dict(epoch=1, serial=w['serial'], windows=[w], negotiations=[])))
        h.add(dict(eligible=True, epoch=2, serial=0, gaps=[a, a]))
        self.assertEqual(h.summary()['credit_history']['accounting'], {'unmatched': 1})
        h.add(dict(eligible=True, epoch=1, serial=0, gaps=[a, dict(a, flags=1)]))
        ledger, = h.summary()['credit_history']['eight_reserved']
        self.assertEqual(ledger['uncredited_writes'], [8, 6, 4, 2])
        self.assertEqual(ledger['eight_written_us'], 32752)
        self.assertEqual(account_writes(w, dict(a, tx=7))['state'], 'unmatched')
        self.assertEqual(account_writes(w, dict(a, flags=1))['state'], 'excluded')
        w['reports'][0]['last_tx_us'] = 1
        self.assertEqual(account_writes(w, a)['state'], 'inconsistent')

    def test_one_pending_write_and_impossible_cancellation(self):
        w, = decode_returns(history(window()))['windows']
        r = w['reports']
        r[2]['flushes'] = 0
        g = dict(end_us=w['end_us'], duration_us=90000, flags=0, errors=0, flushes=0,
                 scan=0, tx=2, credits=2)
        # A fourth return with only one credit leaves both possibilities.
        r[3]['credits'] = 1
        self.assertEqual(account_writes(w, g)['state'], 'ambiguous')
        r[1].update(tx=1, first_tx_us=0, last_tx_us=0, boundary_mask=2)
        result = account_writes(w, g)
        self.assertEqual(result['pending'], [1, 0, 0, 0])
        self.assertEqual(result['uncredited_writes'], [7, 6, 4, 2])
        self.assertNotIn('eight_written_us', result)
        r[1]['boundary_mask'] = 3
        self.assertEqual(account_writes(w, g)['state'], 'inconsistent')
        r[1].update(tx=0, first_tx_us=None, last_tx_us=None, boundary_mask=0)
        for i in range(1, 4):
            r[i]['outstanding_before'] -= 1
        self.assertEqual(account_writes(w, g)['state'], 'inconsistent')
        r[1]['handles'] = 2
        self.assertEqual(account_writes(w, g)['state'], 'excluded')

    def test_positions_before_header_and_timestamp_wrap(self):
        data = history(window(), events=(event(), event(12)), event_serial=0)
        decoded = decode_returns(data)
        w, = decoded['windows']
        self.assertEqual((w['channels'], w['map_age_ms'], w['role']), (58, 234, 0))
        reports = w['reports']
        self.assertEqual([r['buffered_bytes'] for r in reports], [48, 36, 24, 12])
        self.assertEqual([r['outstanding_before'] for r in reports], [8, 6, 4, 2])
        self.assertEqual([r['end_us'] for r in reports], [0xfffffff0, 57, 130, 203])
        self.assertIsNone(reports[1]['first_tx_us'])
        self.assertEqual(reports[0]['boundary_mask'], 4)
        flow, error = decoded['negotiations']
        self.assertEqual((flow['latency_us'], flow['bucket'], flow['local_pending']), (80000, 128, 2))
        self.assertEqual((flow['serial'], error['serial']), (0xffffffff, 0))
        self.assertIsNone(error['latency_us'])

    def test_history_deduplication_across_partial_reads_and_loss(self):
        initial = row(window(0xffffffff), serial=0xffffffff)
        first = row(window(size=1), window(0xffffffff))
        last = row(window(), window(0xffffffff))
        # One missed window and one missed negotiation. A rebind starts a new epoch.
        later = row(window(2, moving=True), serial=2, events=(event(),), event_serial=2)
        new = row(window(2, flags=4), serial=2, epoch=2)
        actual = timing.analyze([initial, first, last, last, later, new])['credit_history']
        self.assertEqual(actual['patterns'], dict(four_pairs_already_buffered=2,
                         four_pairs_one_visible_at_a_time=1, flagged=1))
        self.assertEqual(actual['counts']['missed_windows'], 1)
        self.assertEqual(actual['counts']['missed_negotiations'], 1)
        self.assertEqual(len(actual['negotiations']), 1)
        self.assertEqual(actual['severe'][1]['follow_us'], [73, 73, 73])
        self.assertEqual(actual['severe'][1]['flushes'], 1)
        self.assertEqual(actual['severe'][-1]['buffered_bytes'], [None]*4)
        self.assertNotIn('credit_history', timing.analyze([dict(eligible=False)]))

    def test_shallow_reads_and_incomplete_windows_do_not_prove_a_backlog(self):
        rows = [row(window(1, size=2), serial=1), row(window(2, credits=1), serial=2),
                row(window(3, flags=2), serial=3), row(window(4, flags=32), serial=4)]
        self.assertEqual(timing.analyze(rows)['credit_history']['patterns'],
                         dict(incomplete=1, other_counts=1, flagged=1, mixed_traffic=1))

    def test_credit_underflow_cannot_classify_as_a_clean_queue(self):
        for i in range(4):
            wire = bytearray(window(moving=bool(i % 2)))
            wire[24 + 20*i + 15] = 1  # Two returned but only one outstanding
            detail = timing.analyze([row(wire)])['credit_history']
            self.assertEqual(detail['patterns'], {'credit_underflow': 1})
            self.assertEqual(detail['severe'][0]['outstanding_before'][i], 1)

    def test_bad_sizes_cursors_and_stale_sequence(self):
        data = history(window())
        for bad in (b'', data[:-1], data+b'x', history(window(1)), history(window(), window()),
                    history(window(), events=(event(),)*3)):
            with self.assertRaises(ValueError):
                decode_returns(bad)
        for offset, value in ((0, 2), (1, 99), (2, 5), (34, 0), (35, 80),
                              (40, 0), (53, 16), (58, 0), (61, 64), (63, 16), (73, 200)):
            invalid = bytearray(data)
            invalid[offset] = value
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                decode_returns(invalid)

    def test_skip_only_closed_unchanged_windows_and_refresh_negotiations(self):
        serials = iter([0, 0, 0, 1, 1, 1, 1, 1, 1])
        responses = iter([history(window(size=2)), history(window()),
                          history(window(1), serial=1), history(window(1), serial=1, events=(event(),))])
        now = 0.0

        def wait(seconds):
            nonlocal now
            now += seconds

        def request(device, payload, generation):
            if payload == bytes([11, 6]):
                return dict(eligible=0, epoch=1, serial=next(serials))
            self.assertEqual(payload, bytes([11, 8]))
            return next(responses)

        with patch.object(radio, 'typed_request', request), patch.object(radio, 'decode', lambda x: x), \
                patch.object(radio, 'connection_generation', return_value=3), \
                patch.object(radio.time, 'monotonic', lambda: now), patch.object(radio.time, 'sleep', wait):
            rows = list(radio.capture(None, 1.4, False, credits=True))
        self.assertEqual([i for i, r in enumerate(rows) if 'credit_history' in r], [0, 1, 3, 7])
        detail = timing.analyze(rows)['credit_history']
        self.assertEqual(detail['counts']['unchanged_skips'], 5)
        self.assertEqual(len(detail['negotiations']), 1)

    def test_read_lag_uses_dongle_clock_and_resets_at_rebind(self):
        a = row(window())
        b = row(window())
        a['credit_history']['snapshot_us'] = 0xfffffff0
        b['snapshot_us'] = 0xfffffffe
        other = row(window(), epoch=2)
        other['credit_history']['snapshot_us'] = 5000000
        detail = timing.analyze([a, b, other])['credit_history']
        self.assertEqual(detail['counts']['max_read_interval_us'], 4016)
        self.assertEqual(detail['counts']['max_snapshot_lag_us'], 4002)
        self.assertEqual(detail['severe'][0]['acl_submitted'], [2, 0, 0, 0])
        self.assertEqual(detail['severe'][0]['channels'], 58)

    def test_passive_timeout_keeps_timing_rows_and_preserves_session_fences(self):
        requests = [radio.RequestRejected(5), dict(eligible=0, epoch=1, serial=0),
                    radio.RequestRejected(5), radio.RequestRejected(3)]
        with patch.object(radio, 'typed_request', side_effect=requests) as rpc, \
                patch.object(radio, 'connection_generation', return_value=3), \
                patch.object(radio, 'decode', lambda x: x), patch.object(radio.time, 'sleep'):
            capture = radio.capture(None, 5, False, credits=True)
            samples = [next(capture), next(capture)]
            self.assertTrue(samples[0]['busy'] and samples[0]['device_timeout'])
            self.assertTrue(samples[1]['credits_timeout'])
            self.assertEqual(samples[1]['epoch'], 1)
            with self.assertRaises(radio.RequestRejected):
                next(capture)
            self.assertEqual([call.args[1][1] for call in rpc.call_args_list], [6, 6, 8, 6])
        report = timing.analyze(samples)
        self.assertEqual(report['counts']['device_timeout'], 1)
        self.assertEqual(report['credit_history']['counts']['device_timeout'], 1)

    def test_optional_reader_is_passive_and_never_joins_epochs(self):
        for result, key in ((history(epoch=2), 'credits_link_changed'),
                            (radio.RequestRejected(2), 'credits_busy'), (history(), 'credit_history')):
            calls = []

            def request(device, payload, generation):
                calls.append((payload, generation))
                if payload == bytes([11, 6]):
                    return dict(eligible=1, epoch=1, serial=0)
                if isinstance(result, Exception):
                    raise result
                return result

            with patch.object(radio, 'typed_request', request), patch.object(radio, 'decode', lambda x: x), \
                    patch.object(radio, 'connection_generation', return_value=3):
                actual = next(radio.capture(None, 1, False, credits=True))
            self.assertIn(key, actual)
            self.assertEqual(calls, [(bytes([11, 6]), 3), (bytes([11, 8]), 3)])
            self.assertEqual('credit_history' in actual, key == 'credit_history')
