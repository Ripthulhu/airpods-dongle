import contextlib
import io
import json
import pathlib
import struct
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
import airpods
import airpods_battery as battery
from audio_diagnostics import Unsupported


def fixture():
    return (bytes((1, 44, 3, 0)) + struct.pack('<I', 17) +
            struct.pack('<BBBBII', 80, 5, 1, 0, 100, 4) +
            struct.pack('<BBBBII', 79, 6, 1, 0, 200, 8) +
            struct.pack('<BBBBII', 255, 255, 0, 0, 0xffffffff, 0))


class BatteryStateTest(unittest.TestCase):
    def test_charge_policies_remain_distinct_and_omitted_case_is_unknown(self):
        result = battery.parse_battery_state(fixture())
        self.assertEqual(result.control_session, 17)
        self.assertEqual(result.left.state, 'Optimized Charge Limit')
        self.assertEqual(result.right.state, 'Optimized Battery Charging')
        self.assertEqual((result.left.age_ms, result.right.age_ms), (100, 200))
        self.assertEqual((result.left.revision, result.right.revision), (4, 8))
        self.assertFalse(result.case.observed)
        self.assertIsNone(result.case.age_ms)
        self.assertIsNone(result.case.percent)

    def test_unknown_statuses_are_preserved_without_inventing_full_charge(self):
        for status in (0, 3, 7, 255):
            data = bytearray(fixture())
            data[9] = status
            result = battery.parse_battery_state(data).left
            self.assertEqual((result.raw_status, result.percent, result.state), (status, 80, 'unknown'))

    def test_unavailable_reports_retain_raw_percentage_and_observation_age(self):
        for level, status in ((255, 1), (255, 6), (83, 4)):
            data = bytearray(fixture())
            data[8:10] = bytes((level, status))
            result = battery.parse_battery_state(data).left
            self.assertEqual((result.raw_percent, result.raw_status, result.age_ms), (level, status, 100))
            self.assertEqual(result.state, 'unavailable')
            self.assertIsNone(result.percent)

    def test_rejects_bad_envelopes_records_and_invented_receipts(self):
        original = fixture()
        for size in range(len(original)):
            with self.assertRaises(RuntimeError):
                battery.parse_battery_state(original[:size])
        with self.assertRaises(RuntimeError):
            battery.parse_battery_state(original + b'\0')
        mutations = [(0, 2), (1, 43), (2, 2), (3, 1), (4, 0), (8, 101),
                     (10, 2), (11, 1), (16, 0), (32, 0), (33, 0), (36, 0), (40, 1)]
        for offset, value in mutations:
            data = bytearray(original)
            data[offset] = value
            with self.subTest(offset=offset), self.assertRaises(RuntimeError):
                battery.parse_battery_state(data)
        data = bytearray(original)
        struct.pack_into('<I', data, 12, 0xffffffff)
        with self.assertRaises(RuntimeError):
            battery.parse_battery_state(data)

    def test_saturated_age_and_wrapping_nonzero_revision_remain_observations(self):
        data = bytearray(fixture())
        struct.pack_into('<II', data, 12, 0xfffffffe, 0xffffffff)
        result = battery.parse_battery_state(data).left
        self.assertEqual((result.age_ms, result.revision), (0xfffffffe, 0xffffffff))

    def test_read_uses_selected_generation_and_does_not_retry_unsupported_firmware(self):
        device = object()
        with patch.object(battery, 'typed_request', return_value=fixture()) as request:
            self.assertEqual(battery.read_battery_state(device, 42).control_session, 17)
            request.assert_called_once_with(device, b'\x1c', 42)
        with patch.object(battery, 'typed_request', side_effect=Unsupported('older firmware')) as request:
            with self.assertRaises(Unsupported):
                battery.read_battery_state(device, 42)
            self.assertEqual(request.call_count, 1)

    def test_cli_prints_distinct_states_and_machine_readable_raw_values(self):
        class Device:
            def __init__(self):
                self.closed = False

            def get(self, report):
                self.assert_report = report
                data = bytearray(64)
                struct.pack_into('<I', data, 8, 42)
                return data

            def close(self):
                self.closed = True

        for args in (['battery'], ['battery', '--json']):
            device = Device()
            output = io.StringIO()
            with patch.object(airpods, 'Hid', return_value=device), \
                    patch.object(battery, 'typed_request', return_value=fixture()) as request, \
                    contextlib.redirect_stdout(output):
                self.assertEqual(airpods.main(args), 0)
            self.assertTrue(device.closed)
            request.assert_called_once_with(device, b'\x1c', 42)
            if '--json' in args:
                result = json.loads(output.getvalue())
                self.assertEqual((result['left']['raw_status'], result['right']['raw_status']), (5, 6))
                self.assertIsNone(result['case']['percent'])
            else:
                self.assertIn('Optimized Charge Limit', output.getvalue())
                self.assertIn('Optimized Battery Charging', output.getvalue())
                self.assertIn('Case: unknown (not reported)', output.getvalue())


if __name__ == '__main__':
    unittest.main()
