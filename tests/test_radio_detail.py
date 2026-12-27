# SPDX-License-Identifier: GPL-3.0-only
"""Synthetic USB reports only. Never open a HID device."""
from contextlib import redirect_stderr
from io import StringIO
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
try:
    import radio_timing as radio
finally:
    sys.path.pop(0)


def report(n=0, retry=3, state=3, paired=1, accepted=0, seq=1, wait=7, valid=1):
    head = struct.pack('<4B3I4B2H5I4B', 1, 28, n, 1, 3, 900, n, 0, 1, 0, 0, *([0]*11))
    gaps = struct.pack('<4I2H8B', 500, 45000, 300, 0xffffffff, 696, 0, 2, 0, 1, 2, 0, 0, 0, 0) * n
    services = struct.pack('<3I4B', 0, 0, 0, 4, 0, 0, 0) * n
    sample = struct.pack('<4B6I', 1, retry, 0xfd if retry == 4 else 0, accepted, seq,
                         0xfffffff0 if retry >= 2 else 0, 120 if retry == 3 else 0,
                         456 if retry == 3 else 0, 0, 0)
    counters = [1000 + k for k in range(32)] if state == 3 else [0]*32
    detail = struct.pack('<4B5I2H32HIBB10sI', 1, state, 0xfc if state == 4 else 0, paired,
                         0xffffff00 if retry else 0, 300 if state >= 2 else 0,
                         520 if state == 3 else 0, 1 if state >= 2 else 0, 2 if state == 3 else 0,
                         73 if retry == 3 else 0, 0xfedc if retry == 3 else 0, *counters,
                         5017*valid, valid, valid, bytes(range(10)) if valid else bytes(10), wait)
    return head + gaps + services + sample + detail


class DetailDecoderTest(unittest.TestCase):
    def test_layout_and_wrap(self):
        data = report(n=7)
        self.assertEqual(len(data), 496)
        row = radio.decode_detail(data)
        self.assertEqual(row.pop('detail'), dict(
            version=1, state=3, error=0, paired=1, requested_us=0xffffff00, sent_us=300,
            reply_us=520, start_serial=1, end_serial=2, ratio=73, rx_score_raw=0xfedc,
            histogram=list(range(1000, 1032)), map_age_ms=5017, afh_mode=1, map_valid=1,
            afh_map='00010203040506070809', wait_serial=7))
        self.assertEqual(row, radio.decode_service(data[:-112]))
        self.assertEqual(row['gaps'][-1]['service']['commands'], ['rssi'])

    def test_partial_and_legacy_results(self):
        for retry, state, paired in [(0, 0, 0), (1, 0, 1), (2, 0, 1), (4, 0, 1),
                                     (3, 0, 0), (3, 1, 1), (3, 2, 1), (3, 4, 1)]:
            with self.subTest(retry=retry, state=state):
                d = radio.decode_detail(report(retry=retry, state=state, paired=paired, valid=0))['detail']
                self.assertIsNone(d['histogram'])
                self.assertEqual((d['map_age_ms'], d['afh_mode'], d['afh_map']), (None, None, None))
                self.assertEqual((d['ratio'], d['rx_score_raw']),
                                 (73, 0xfedc) if retry == 3 else (None, None))

    def test_reject_inconsistent_reports(self):
        data = report()
        for bad in (b'', data[:-1], data+b'x', report(n=8), report(state=3, paired=0),
                    report(retry=2, state=1), report(retry=3, state=0), report(state=5)):
            with self.assertRaises(ValueError):
                radio.decode_detail(bad)
        for offset, value in ((0, 0), (2, 1), (3, 2), (96, 2), (97, 2), (107, 128)):
            bad = bytearray(data)
            bad[-112+offset] = value
            with self.assertRaises(ValueError):
                radio.decode_detail(bad)
        for offset, stamp in ((4, 1), (8, 119), (12, 299), (12, 1000001-256)):
            bad = bytearray(data)
            struct.pack_into('<I', bad, len(data)-112+offset, stamp)
            with self.assertRaises(ValueError):
                radio.decode_detail(bad)
        bad = bytearray(report(state=2))
        bad[-112+28] = 1
        with self.assertRaises(ValueError):
            radio.decode_detail(bad)


class Clock:
    now = 0.

    def monotonic(self):
        return self.now

    time = monotonic

    def sleep(self, seconds):
        self.now += seconds


class DetailCaptureTest(unittest.TestCase):
    def run_capture(self, change=False, failure=None, credits=False):
        clock = Clock()
        asks = []

        def request(device, payload, generation):
            self.assertEqual(payload[0], 11)
            self.assertIn(payload[1], (8, 11, 12) if credits else (11, 12))
            if payload[1] == 8:
                return struct.pack('<4B4I', 1, 104, 0, 0, 3, 900, 0, 0)
            wait = 0 if change and clock.now > 2.4 else 0xffffffff
            if payload[1] == 12:
                asks.append(clock.now)
                if len(asks) == 1 and failure in (2, 5):
                    raise radio.RequestRejected(failure)
                return report(retry=1, state=0, accepted=1, wait=wait, seq=len(asks))
            if not asks:
                return report(state=4, wait=wait, seq=0)  # previous session
            if failure == 'fced':
                return report(retry=4, state=0, seq=len(asks), wait=wait)
            return report(state=4 if failure == 'fdce' else 3, seq=len(asks), wait=wait)

        with patch.object(radio, 'time', clock), patch.object(radio, 'typed_request', request), \
                patch.object(radio, 'connection_generation', return_value=3):
            rows = list(radio.capture(None, 10, False, credits=credits, detail=True))
        self.assertTrue(all(not row['requested'] for row in rows if not row.get('busy')))
        self.assertGreaterEqual(asks[0], 2)
        self.assertTrue(all(b-a >= 2 for a, b in zip(asks, asks[1:])))
        return rows, asks

    def test_new_wait_advances_probe_without_extra_polls(self):
        baseline, regular = self.run_capture()
        rows, early = self.run_capture(change=True, credits=True)
        self.assertEqual(len(rows), len(baseline))
        self.assertEqual(regular[0], early[0])
        self.assertLess(early[1], regular[1])
        self.assertGreaterEqual(early[2]-early[1], 2.5)
        self.assertEqual(sum(row['retry_requested'] for row in rows), len(early))
        self.assertTrue(any('credit_history' in row for row in rows))
        self.assertTrue(any('credits_unchanged' in row for row in rows))

    def test_failed_command_stops_requests_but_keeps_reading(self):
        for failure in ('fced', 'fdce', 5):
            rows, asks = self.run_capture(change=True, failure=failure)
            self.assertEqual(len(asks), 1)
            self.assertFalse(rows[-1]['retry_requested'])
        rows, asks = self.run_capture(failure=2)
        self.assertGreater(len(asks), 1)
        self.assertEqual(sum(bool(row.get('busy')) for row in rows), 1)

    def test_detail_cli_conflicts_and_duration(self):
        for args in (['--seconds', '7'], ['--seconds', '8', '--clocks'],
                     ['--seconds', '8', '--retries'], ['--seconds', '8', '--events']):
            with patch.object(sys, 'argv', ['radio_timing', '--detail', *args]), \
                    redirect_stderr(StringIO()), patch.object(radio, 'Hid') as hid:
                with self.assertRaises(SystemExit):
                    radio.main()
                hid.assert_not_called()
