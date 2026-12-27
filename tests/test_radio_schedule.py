# SPDX-License-Identifier: GPL-3.0-only
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
try:
    import radio_timing as radio
finally:
    sys.path.pop(0)


def simulate(oversleep, clocks=True, busy_first=False):
    class Timer:
        now = 0

        def monotonic(self):
            return self.now

        time = monotonic

        def sleep(self, seconds):
            self.now += seconds + oversleep

    timer = Timer()
    reads, probes = [], []

    def request(device, payload, generation):
        reads.append(timer.now)
        if payload == b'\x0b\x07':
            probes.append(timer.now)
            if busy_first and len(probes) == 1:
                raise radio.RequestRejected(2)
        return {'epoch': 1, 'eligible': 1}

    with patch.object(radio, 'time', timer), patch.object(radio, 'typed_request', request), \
            patch.object(radio, 'decode', lambda x: x), patch.object(radio, 'connection_generation'):
        list(radio.capture(None, 600, clocks))
    return reads, probes


class RadioScheduleTest(unittest.TestCase):
    def test_seeded_deadlines_spread_phases_without_extra_reads(self):
        for oversleep in (0, 1 / 3000):
            with self.subTest(oversleep=oversleep):
                reads, probes = simulate(oversleep)
                self.assertEqual(simulate(oversleep, clocks=False), (reads, []))
                self.assertEqual(simulate(oversleep), (reads, probes))
                self.assertGreaterEqual(probes[0], 2)
                self.assertTrue(all(37.3 <= b - a < 39.5 for a, b in zip(probes, probes[1:])))
                bins = {round(t * 1_000_000) % 80_000 // 10_000 for t in probes}
                self.assertGreaterEqual(len(bins), 6)

    def test_busy_probe_still_consumes_its_slot(self):
        self.assertEqual(simulate(0, busy_first=True), simulate(0))
