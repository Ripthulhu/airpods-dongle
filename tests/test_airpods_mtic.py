import contextlib
import io
import json
import pathlib
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
import airpods
import airpods_mtic as mtic


VERSION = (9, 1, 47, 0)
PEER = b'123456'
RAW = (struct.pack('>11I', 2, 44, 560, *VERSION, 84, 0, 44, 40) +
       struct.pack('>I4s8I', 40, b'MTIC', 0, 0, 0, 0, 84, 25, 109, 451) +
       struct.pack('>II5sIII', 0x20158200, 5, b'A3064', 0x20158201, 4, 0x00110001) + bytes(451))
OFFER = struct.pack('>4sHH5IH', b'MTIC', 10, 7, *VERSION, len(RAW), 1)
READY = bytes([1, 1, 6, 0])+b'A3064'+struct.pack('>4I', *VERSION)+OFFER


class MticTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = pathlib.Path(temp.name)/'asset.bin'
        self.raw = RAW
        self.sent = []
        transport = patch.object(mtic, 'typed_request', self.exchange)
        transport.start()
        self.addCleanup(transport.stop)

    def exchange(self, device, p, generation):
        self.assertEqual((generation, p[0]), (71, 31))
        op = p[1]
        self.sent.append(op)
        if op == 1:
            self.assertEqual(p[2:], b'\x01'+PEER+struct.pack('<I', 71))
            return b'\x01ABCD'
        self.assertEqual(p[2:6], b'ABCD')
        if op == 2:
            return b'\x01\x02'+READY[2:] if 4 in self.sent else READY
        if op == 3:
            if self.sent.count(3) == 1:
                return b''
            offset, = struct.unpack_from('<I', p, 6)
            return p[6:]+self.raw[offset:offset+448]
        if op == 4:
            self.assertEqual(self.path.read_bytes(), self.raw)
        else:
            self.assertEqual(op, 5)
        return b''

    def collect(self, *, finish=False):
        return mtic.collect(None, 71, PEER, self.path, finish=finish)

    def test_default_saves_syncs_and_closes_without_completion(self):
        with patch.object(mtic.os, 'fsync', wraps=mtic.os.fsync) as sync:
            result = mtic.collect(None, 71, PEER, self.path)
        sync.assert_called_once()
        self.assertEqual(self.path.read_bytes(), RAW)
        self.assertEqual(result['completion'], 'not_requested')
        self.assertEqual(self.sent, [1, 2, 3, 3, 3, 5])

    def test_cli_requires_explicit_full_finish_flag(self):
        with patch.object(airpods, 'Hid') as hid, patch.object(mtic, 'collect', return_value={}) as collect:
            hid.return_value.get.return_value = bytes(8)+struct.pack('<I', 71)+PEER+bytes(46)
            for args in ([], ['--finish']):
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(0, airpods.main(['collect-mtic', str(self.path), *args]))
                collect.assert_called_once_with(hid.return_value, 71, PEER, str(self.path), finish=bool(args))
                collect.reset_mock()
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                airpods.main(['collect-mtic', str(self.path), '--fin'])
            collect.assert_not_called()

    def test_receiver_summary_is_optional_private_and_does_not_consume(self):
        raw = bytearray(RAW)
        raw[109:121] = b'private data'
        raw[109+0x35] = 2
        struct.pack_into('<I', raw, 109+0x40, 0x9102f0)
        struct.pack_into('<IBBBH5H', raw, 109+0x4c, 0x110001, 1, 2, 3, 70, 5, 6, 7, 8, 9)
        struct.pack_into('<II', raw, 109+0x7d, 0xfffffffe, 240)
        self.raw = raw
        with patch.object(airpods, 'Hid') as hid, contextlib.redirect_stdout(io.StringIO()) as out:
            hid.return_value.get.return_value = bytes(8)+struct.pack('<I', 71)+PEER+bytes(46)
            self.assertEqual(0, airpods.main(['receiver-report']))
        self.assertNotIn('private', out.getvalue())
        report, = json.loads(out.getvalue())['reports']
        self.assertEqual((report['kind'], report['side'], report['role']), ('audio', 2, 1))
        self.assertEqual(report['silent_packets'], 0xfffffffe)
        self.assertEqual(report['raw_55'], [5, 6, 7, 8, 9])
        self.assertFalse(self.path.exists())
        self.assertNotIn(4, self.sent)
        self.assertEqual(5, self.sent[-1])
        with self.assertRaises(RuntimeError):
            mtic.collect(None, 71, PEER, finish=True)
        for offset in (0x35, 0x41, 0x4c, 0x50):
            damaged = bytearray(raw[109:])
            damaged[offset] ^= 0x80
            self.assertIsNone(mtic._report(raw[84:109], damaged))
        for changed in (1, 2):
            altered = bytearray(READY)
            altered[9 if changed == 1 else 12] ^= 1
            self.sent.clear()
            with patch.dict(globals(), READY=bytes(altered)):
                self.assertEqual([], mtic.collect(None, 71, PEER)['reports'])

    def test_audio_report_keeps_volume_radio_and_swap_evidence_separate(self):
        meta = struct.pack('>II5sIII', 0x20158200, 5, b'A3064', 0x20158201, 4, 0x110001)
        row = bytearray(451)
        row[0x35] = row[0x50] = 1
        struct.pack_into('<I', row, 0x40, 0x9102f0)
        struct.pack_into('<I', row, 0x4c, 0x110001)
        struct.pack_into('<6B3H', row, 0x85, 1, 25, 72, 2, 25, 36, 256, 0, 0xffff)
        struct.pack_into('<4I', row, 0xa1, 0xffffffff, 2, 0x12345678, 4)
        row[0x1b1:] = bytes([9, 1, 2, 3, 4, *range(5, 12), 7, 6, 127, 128, 255, 0])
        report = mtic._report(meta, row)
        for field, expected in (('mode', [1, 2, 256]), ('level', [25, 25, 0]), ('hw_level', [72, 36, 65535])):
            self.assertEqual([report[f'volume_{field}_{part}'] for part in ('start', 'end', 'changes')], expected)
        self.assertEqual([report[k] for k in ('esco_gcount', 'esco_bcount', 'a2dp_gcount', 'a2dp_bcount')],
                         [0xffffffff, 2, 0x12345678, 4])
        self.assertEqual([report[k] for k in ('swap_requests', 'swap_requests_bad_pri_snr',
                         'swap_requests_bad_pri_afh', 'swap_requests_bad_pri_retx',
                         'swap_requests_cooldown_expiry', 'swaps_completed', 'swaps_with_regression')],
                         [9, 1, 2, 3, 4, 7, 6])
        self.assertEqual(report['swap_blocked_cooldown_bins'], tuple(range(5, 12)))
        self.assertEqual([report[f'swap_{k}_improvement'] for k in ('peak_snr', 'avg_snr', 'peak_rssi', 'avg_rssi')],
                         [127, -128, -1, 0])
        self.assertIsNone(mtic._report(meta, row[:433]))
        self.assertIsNone(mtic._report(meta, row + b'\x00'))

    def test_reviewed_layouts_and_unknown_rows(self):
        for event, (size, kind, _) in mtic.SCHEMAS.items():
            meta = struct.pack('>IIIII5s', 0x20158201, 4, event, 0x20158200, 5, b'A3064')
            data = bytearray(size)
            data[0x35] = 1
            struct.pack_into('<I', data, 0x40, 0x9102f0)
            struct.pack_into('<IB', data, 0x4c, event, 2)
            self.assertEqual(kind, mtic._report(meta, data)['kind'])
            self.assertIsNone(mtic._report(meta, data[:-1]))
            self.assertIsNone(mtic._report(meta[:-1]+b'3', data))
            self.assertIsNone(mtic._report(meta[:12]+meta[:12]+b'0', data))
        self.assertEqual(1, mtic.collect(None, 71, PEER)['unknown_rows'])

    def test_battery_fields_keep_unknowns_and_units(self):
        meta = struct.pack('>II5sIII', 0x20158200, 5, b'A3064', 0x20158201, 4, 0x90000)
        data = bytearray(1015)
        data[0x35] = 1
        struct.pack_into('<Hhhh', data, 0x85, 88, 34, 15, -7)
        struct.pack_into('<H', data, 0x91, 52)
        struct.pack_into('<I', data, 0x71, 0xffffffff)
        report = mtic._report(meta, data)
        self.assertEqual(88, report['cycles'])
        self.assertEqual(52, report['capacity_mah'])
        self.assertEqual(-7, report['temperature_c']['minimum'])
        self.assertIsNone(report['charging_seconds'])
        struct.pack_into('<Hhhh', data, 0x85, 65535, 34, 55, -7)
        self.assertIsNone(mtic._report(meta, data)['temperature_c'])
        self.assertIsNone(mtic._report(meta, data)['cycles'])
        data = data[:213]
        meta = meta[:-4]+struct.pack('>I', 0x80000)
        struct.pack_into('<H', data, 0x8d, 525)
        self.assertEqual(52.5, mtic._report(meta, data)['capacity_mah'])
        data[0x35] = 3
        self.assertIsNone(mtic._report(meta, data))

    def test_only_finish_after_complete_validated_file(self):
        result = self.collect(finish=True)
        self.assertEqual(result['completion'], 'confirmed')
        self.assertEqual((result['source'], result['bytes']), ('A3064', 560))
        self.assertEqual(self.sent, [1, 2, 3, 3, 3, 4, 2, 5])
        self.assertEqual(self.path.read_bytes(), RAW)
        with self.assertRaises(RuntimeError):
            self.collect()
        self.assertEqual(self.sent.count(1), 1)

    def test_bad_sections_do_not_finish(self):
        for offset, value in ((4, 45), (8, 999), (12, 8), (28, 561), (36, 0),
                              (40, 0), (44, 41), (48, 0), (68, 0), (72, 0), (72, 26),
                              (76, 108), (80, 0), (80, 452)):
            self.raw = bytearray(RAW)
            struct.pack_into('>I', self.raw, offset, value)
            with self.subTest(offset=offset), self.assertRaises(RuntimeError):
                self.collect(finish=True)
            self.assertFalse(self.path.exists())
            self.assertNotIn(4, self.sent)
            self.assertEqual(self.sent[-1], 5)

    def test_every_descriptor_and_global_span_checked_before_completion(self):
        # A nonempty global section, two adjacent descriptors, four distinct spans.
        raw = (struct.pack('>11I', 2, 44, 134, *VERSION, 124, 2, 44, 80) +
               struct.pack('>I4s8I', 40, b'MTIC', 0, 0, 0, 0, 126, 2, 128, 2) +
               struct.pack('>I4s8I', 40, b'MTIC', 0, 0, 0, 0, 130, 2, 132, 2) + bytes(10))
        mtic.validate_asset(raw, VERSION, 134, 2)
        ready = READY[:25]+struct.pack('>4sHH5IH', b'MTIC', 10, 7, *VERSION, 134, 2)
        for offset, value in ((88, 0), (108, 124), (108, 128), (112, 0), (116, 131), (120, 0), (120, 3)):
            corrupt = bytearray(raw)
            struct.pack_into('>I', corrupt, offset, value)
            replies = [b'\x01ABCD', ready, bytes(4)+corrupt, b'']
            with self.subTest(offset=offset, value=value), patch.object(mtic, 'typed_request', side_effect=replies) as tx:
                with self.assertRaises(RuntimeError):
                    self.collect(finish=True)
                self.assertEqual([x.args[1][1] for x in tx.call_args_list], [1, 2, 3, 5])
                self.assertFalse(self.path.exists())

    def test_unsupported_source_and_bad_range(self):
        for offset, value in ((0, 2), (2, 4), (3, 1), (4, 0), (25, 0), (30, 2), (32, 0), (54, 65)):
            status = bytearray(READY)
            status[offset] = value
            with self.subTest(offset=offset), self.assertRaises(RuntimeError):
                mtic._offer(status)
        self.assertIsNone(mtic._offer(bytes([1])+bytes(54)))
        with patch.object(mtic, 'typed_request', side_effect=[b'\x01ABCD', READY, b'\x01\0\0\0bad', b'']) as req:
            with self.assertRaises(RuntimeError):
                self.collect(finish=True)
            self.assertEqual([x.args[1][1] for x in req.call_args_list], [1, 2, 3, 5])

    def test_no_completion_on_write_failure(self):
        with patch.object(mtic.os, 'fsync', side_effect=OSError('disk error')), self.assertRaises(OSError):
            self.collect(finish=True)
        self.assertNotIn(4, self.sent)
        self.assertEqual(self.sent[-1], 5)
        self.assertEqual(list(self.path.parent.iterdir()), [])
        self.sent.clear()
        self.assertEqual(self.collect(finish=True)['completion'], 'confirmed')
        self.assertEqual(self.path.read_bytes(), RAW)

    def test_motion_status_is_read_only(self):
        status = bytes([1, 0, 16, 2, 50, 0, 0, 0])+struct.pack('<6I', 10, 44, 38, 0, 38, 71)
        with patch.object(airpods, 'Hid') as hid, patch.object(airpods, 'typed_request', return_value=status) as tx:
            hid.return_value.get.return_value = bytes(8)+struct.pack('<I', 71)+bytes(52)
            with contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertEqual(0, airpods.main(['motion-status']))
            tx.assert_called_once_with(hid.return_value, b'\x1e', 71)
            result = json.loads(output.getvalue())
            self.assertEqual((result['accepted'], result['withheld_no_role'], result['advertised']), (38, 38, None))
