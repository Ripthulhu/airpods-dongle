import importlib.util
import json
import pathlib
import struct
import sys
import unittest
from types import SimpleNamespace
from unittest.mock import patch, mock_open

path = pathlib.Path(__file__).resolve().parents[1] / 'tools/audio_diagnostics.py'
spec = importlib.util.spec_from_file_location('audio_diagnostics', path)
diagnostics = importlib.util.module_from_spec(spec)
spec.loader.exec_module(diagnostics)
sys.modules['audio_diagnostics'] = diagnostics
profile_spec = importlib.util.spec_from_file_location('audio_profile', path.with_name('audio_profile.py'))
profile = importlib.util.module_from_spec(profile_spec)
profile_spec.loader.exec_module(profile)


class FakeHid:
    generation = 42

    def __init__(self, payload, busy=False, unsupported=False):
        self.payload = payload
        self.report = bytearray(64)
        self.report[:7] = bytes((3,)) + diagnostics.HEADER
        struct.pack_into('<II', self.report, 8, 42, 100)
        self.report[21] = 1 if busy else 3
        self.writes = []
        self.unsupported = unsupported

    def get(self, report):
        if report == 3:
            return self.report[:]
        output = bytearray(64)
        output[:7] = bytes((2,)) + diagnostics.HEADER
        struct.pack_into('<I', output, 8, self.generation)
        return output

    def set(self, data):
        self.writes.append(bytes(data))
        self.report = data[:]
        if data[7] == 7:
            assert ((data[20] == 1 and data[22] in (5, 9, 11, 13, 15, 19)) or
                    (data[20] == 2 and data[22] == 11 and data[23] in (1, 2, 4, 5)) or
                    (data[20] == 2 and data[22] == 18 and data[23] in (0, 1)))
            self.report[21] = 1
            struct.pack_into('<H', self.report, 18, data[20])
        else:
            assert data[7] in (4, 6)
            self.report[7] = 7  # Device replies retain the original typed operation.
            if self.unsupported:
                self.report[21] = 4
                self.report[22] = 7
                return
            offset = 0 if data[7] == 6 else struct.unpack_from('<H', data, 18)[0]
            page = self.payload[offset:offset + 42]
            self.report[21] = 3
            struct.pack_into('<HHB', self.report, 16, len(self.payload), offset, len(page))
            self.report[22:22 + len(page)] = page


class AudioDiagnosticsTests(unittest.TestCase):
    def test_streaming_performance_keeps_audio_counts_with_unavailable_heap(self):
        audio, perf = bytearray(20), bytearray(64)
        audio[0] = perf[0] = 1
        struct.pack_into('<I', perf, 28, 1234)
        struct.pack_into('<4I', perf, 48, 253968, 0xffffffff, 0xffffffff, 0xffffffff)
        with patch.object(diagnostics, 'feature', side_effect=[audio, perf]):
            data = diagnostics.sample(FakeHid(b""), trace=False)['performance']
        self.assertEqual((data['encoded_units'], data['heap_capacity']), (1234, 253968))
        for field in ('heap_allocated', 'heap_remaining', 'heap_arena'):
            self.assertIsNone(data[field])

    def test_radio_read_is_cached_bounded_and_preserves_signed_units(self):
        data=bytearray(128);data[:4]=bytes((1,128,7,31));data[64:68]=bytes((1,9,3,0))
        struct.pack_into('<IIH',data,4,10000,7,0x123)
        data[14:21]=bytes((2,8,244,200,252,9,1));data[21]=0x55
        struct.pack_into('<5I',data,32,200,400,600,0xffffffff,800)
        struct.pack_into('<II',data,52,12,3400)
        struct.pack_into('<15I',data,68,192000,256000,174000,3,0,9000,3,4,1000,
                         128000,0,0,8,12,7)
        fake=FakeHid(data)
        result=diagnostics.sample(fake,radio=True)
        self.assertEqual(set(result),{'time','radio'})
        radio=result['radio']
        self.assertEqual(radio['rssi_relative_db'],-12)
        self.assertEqual(radio['tx_power_dbm'],-4)
        self.assertEqual(radio['max_tx_power_dbm'],9)
        self.assertIsNone(radio['age_ms']['max_tx_power'])
        self.assertEqual(radio['handle'],0x123)
        self.assertEqual(radio['adaptive']['current_bps'],192000)
        self.assertEqual(radio['adaptive']['target_bps'],174000)
        self.assertEqual(radio['adaptive']['reason'],'pressure')
        self.assertTrue(radio['adaptive']['variable'])
        self.assertEqual([p[22] for p in fake.writes if p[7]==7],[19])
        data[3]=0
        radio=diagnostics.decode_radio(data)
        self.assertIsNone(radio['rssi_relative_db'])
        self.assertIsNone(radio['afh_map'])
        self.assertIsNone(radio['afh_mode'])
        for bad in (data[:-1], bytes(128)):
            with self.assertRaises(RuntimeError):diagnostics.decode_radio(bad)
        for offset,value in ((0,2),(1,127),(2,8),(3,32),(14,32),(15,32),(64,2),(65,16),(66,7)):
            bad=data[:];bad[offset]=value
            with self.assertRaises(RuntimeError):diagnostics.decode_radio(bad)
        with self.assertRaises(diagnostics.Unsupported):
            diagnostics.sample(FakeHid(data,unsupported=True),radio=True)

    def test_linux_selects_serial_across_audio_and_control_personalities(self):
        devices = {10: (0xcafe, 0x4015, 'PC'), 11: (0xcafe, 0x4005, 'PHONE'),
                   12: (0xcafe, 0x4016, 'OTHER'), 13: (0xcafe, 0x4015, 'PC')}
        def ioctl(fd, command, data, mutable):
            vid, pid, serial = devices[fd]
            self.assertTrue(mutable)
            if command == 0x80084803:
                struct.pack_into('<IHH', data, 0, 3, vid, pid)
            elif command == 0xC0404807:
                self.assertEqual(data[0], 2)
                if fd == 13:  # Motion interface, same serial and report ID.
                    data[1] = 30
                    return 2
                data[1:7] = diagnostics.HEADER
                return 64
            else:
                self.assertEqual(command, 0x81004808)
                data[:len(serial)] = serial.encode()
        with patch.dict(sys.modules, {'fcntl': SimpleNamespace(ioctl=ioctl)}), \
             patch.multiple(diagnostics.os, name='posix', O_CLOEXEC=0, create=True), \
             patch.object(diagnostics.glob, 'glob', return_value=['a', 'b', 'c', 'd']), \
             patch.object(diagnostics.os, 'open', side_effect=lambda path, _: {'a':10,'b':11,'c':12,'d':13}[path]), \
             patch.object(diagnostics.os, 'close') as close:
            device = diagnostics.Hid('PHONE')
            self.assertEqual(device.handle, 11)
            self.assertEqual(device.serial, 'PHONE')
            self.assertEqual([call.args[0] for call in close.call_args_list], [10, 12, 13])
            device.close()
            self.assertEqual(close.call_args.args, (11,))
            close.reset_mock()
            with self.assertRaisesRegex(RuntimeError, 'exactly one matching'):
                diagnostics.Hid()
            self.assertEqual(sorted(call.args[0] for call in close.call_args_list), [10, 11, 12, 13])
            close.reset_mock()
            device = diagnostics.Hid('PC')
            self.assertEqual(device.handle, 10)
            device.close()
            with patch.object(diagnostics.glob, 'glob', return_value=['a']):
                device = diagnostics.Hid()
                self.assertEqual(device.serial, 'PC')
                device.close()

    def test_inspection_is_disabled_after_capture_error(self):
        with patch.object(sys,'argv',['audio_diagnostics.py','--inspect','--seconds','1','--output','capture.jsonl']), \
             patch.object(diagnostics,'Hid') as hid, \
             patch.object(diagnostics,'sample',side_effect=RuntimeError('lost audio')), \
             patch.object(diagnostics,'_transaction') as transact, patch('builtins.open',mock_open()):
            hid.return_value.get.return_value = FakeHid(b'').get(2)
            with self.assertRaisesRegex(RuntimeError,'lost audio'):diagnostics.main()
            self.assertEqual([c.args[1:] for c in transact.call_args_list], [(bytes((14, 1)), 42), (bytes((14, 0)), 42)])
            hid.return_value.close.assert_called_once()
    def test_audio_inspect_layout(self):
        data=bytearray(400);data[:4]=bytes((1,3,0,4));data[68:72]=b'ABCD'
        struct.pack_into('<I',data,8+10*4,2);data[80:82]=b'EF'
        decoded=diagnostics.decode_inspect(data)
        self.assertEqual(decoded['asc_hex'],'41424344')
        self.assertEqual(decoded['au_hex'],'4546')
        self.assertEqual(diagnostics.feature(FakeHid(data),13),data)
        with self.assertRaises(RuntimeError):diagnostics.decode_inspect(data[:-1])
    def test_read_only_pagination(self):
        payload = bytes(range(256)) * 2
        fake = FakeHid(payload)
        self.assertEqual(diagnostics.feature(fake, 11), payload)
        self.assertEqual(len(fake.writes), 14)

    def test_refuses_settings_and_existing_transaction(self):
        fake = FakeHid(bytes(20))
        with self.assertRaises(ValueError):
            diagnostics.feature(fake, 4)
        self.assertFalse(fake.writes)
        fake = FakeHid(bytes(20), busy=True)
        with self.assertRaises(RuntimeError):
            diagnostics.feature(fake, 9)
        self.assertFalse(fake.writes)

    def test_old_firmware_unsupported(self):
        with self.assertRaises(diagnostics.Unsupported):
            diagnostics.feature(FakeHid(bytes(20), unsupported=True), 11)

    def test_bounded_flush_comparison_command(self):
        for enabled in (0, 1):
            fake = FakeHid(b'')
            self.assertEqual(diagnostics._transaction(fake, bytes((18, enabled))), b'')
            self.assertEqual(fake.writes[0][22:24], bytes((18, enabled)))
        for malformed in (b'\x12', b'\x12\x02', b'\x12\x01\x00'):
            fake = FakeHid(b'')
            with self.assertRaises(ValueError):
                diagnostics._transaction(fake, malformed)
            self.assertFalse(fake.writes)
        with self.assertRaises(diagnostics.Unsupported):
            diagnostics._transaction(FakeHid(b'', unsupported=True), bytes((18, 1)))

    def test_trace_distinguishes_zero_receipt_refill_and_new_packet_origin(self):
        data = bytearray(512)
        data[:3] = bytes((1, 16, 5))
        struct.pack_into('<4I', data, 128, 100, 18, 150, 8)
        struct.pack_into('<4I', data, 144, 200, 19, 150, 0)
        struct.pack_into('<4I', data, 160, 300, 15, 20000, 38000)
        struct.pack_into('<4I', data, 176, 400, 17, 19200, 41)
        struct.pack_into('<4I', data, 192, 500, 16, (1 << 16) | 5328, 2**32-48)
        write, report, loss, origin, refill = diagnostics.decode_trace(data)['events']
        self.assertEqual((write['target_ms'], report['pending_target_ms'], report['delay_tenths_ms']), (150, 150, 0))
        self.assertEqual((loss['kind'], loss['accepted_audio_deficit_us']), ('usb_zero_restore_restart', 20000))
        self.assertEqual((origin['previous_timestamp'], origin['previous_au']), (19200, 41))
        self.assertEqual((refill['stop'], refill['goal_frames'], refill['gained_frames']), ('reserve', 5328, -48))

    def test_cancelled_grant_is_measured_before_suspend(self):
        data = bytearray(512)
        data[:3] = bytes((1, 16, 1))
        struct.pack_into('<4I', data, 128, 82100, 20, 66, 60)
        self.assertEqual(diagnostics.decode_trace(data)['events'], [
            dict(time_us_wrapped=82100, kind='usb_cancelled_grant', a=66, b=60,
                 grant_wait_ms=66, transport_budget_ms=60)])

    def test_grant_poll_and_drain_progress_are_distinct(self):
        data = bytearray(512)
        data[:3] = bytes((1, 16, 3))
        struct.pack_into('<4I', data, 128, 100000, 21, 90000, 86000)
        struct.pack_into('<4I', data, 144, 120000, 22, 62, 8000)
        struct.pack_into('<4I', data, 160, 320000, 23, 40, 0xffffffff)
        poll, finish, stop = diagnostics.decode_trace(data)['events']
        self.assertEqual((poll['kind'], poll['last_submit_age_us'], poll['queued_packet_age_us']),
                         ('usb_grant_poll', 90000, 86000))
        self.assertEqual((finish['kind'], finish['drain_elapsed_ms'], finish['submit_delta_from_drain_grant_us']),
                         ('usb_drain_finish', 62, 8000))
        self.assertEqual(stop['kind'], 'usb_drain_stop')
        self.assertIsNone(stop['submit_delta_from_drain_grant_us'])

    def test_usb_restart_stages_include_first_program_submission(self):
        data = bytearray(512)
        data[:3] = bytes((1, 16, 5))
        for i, elapsed in enumerate((123, 125, 125, 589, 689)):
            struct.pack_into('<4I', data, 128+16*i, elapsed*1000, 24, i+1, elapsed)
        steps = diagnostics.decode_trace(data)['events']
        self.assertEqual([e['stage'] for e in steps], [
            'suspend_accepted', 'encoder_reset', 'request_start', 'start_accepted', 'program_submitted'])
        self.assertEqual(steps[-1]['recovery_elapsed_ms'], 689)

    def test_usb_radio_queue_distinguishes_link_credit_age_and_shared_buffer(self):
        data = bytearray(512)
        data[:3] = bytes((1, 16, 3))
        struct.pack_into('<4I', data, 128, 100000, 25, 0x01040702, 94)
        struct.pack_into('<4I', data, 144, 110000, 25, 0x00070700, 0)
        struct.pack_into('<4I', data, 160, 120000, 25, 0x80000707, 0xffffffff)
        busy, full, unknown = diagnostics.decode_trace(data)['events']
        self.assertEqual(busy, dict(time_us_wrapped=100000, kind='usb_radio_queue', a=0x01040702, b=94,
                                    free_acl_slots=2, effective_acl_limit=7, airpods_outstanding_acl_packets=4,
                                    packet_buffer_reserved=True, last_completion_age_ms=94))
        self.assertIs(busy['packet_buffer_reserved'], True)
        self.assertEqual((full['free_acl_slots'], full['airpods_outstanding_acl_packets'],
                          full['last_completion_age_ms']), (0, 7, 0))
        self.assertIs(unknown['packet_buffer_reserved'], False)
        self.assertIsNone(unknown['last_completion_age_ms'])

    def test_usb_stream_repair_separates_trimmed_frames_from_elapsed_time(self):
        data = bytearray(512)
        stages = ('trim', 'remeasure', 'complete', 'fallback', 'cancel', 5)
        data[:3] = bytes((1, 16, len(stages)))
        for i, value in enumerate((4354, 121, 1089, 101, 0, 77)):
            struct.pack_into('<4I', data, 128+16*i, 100000+i, 26, i, value)
        events = diagnostics.decode_trace(data)['events']
        self.assertEqual(tuple(e['stage'] for e in events), stages)
        self.assertEqual(events[0], dict(time_us_wrapped=100000, kind='usb_stream_repair',
                                         a=0, b=4354, skipped_source_frames=4354, stage='trim'))
        self.assertEqual([e['repair_elapsed_ms'] for e in events[1:5]], [121, 1089, 101, 0])
        self.assertTrue(all('skipped_source_frames' not in e for e in events[1:]))
        self.assertEqual(events[-1], dict(time_us_wrapped=100005, kind='usb_stream_repair',
                                          a=5, b=77, stage=5))

    def test_unsent_idle_packet_is_distinct_from_pcm_overflow(self):
        data = bytearray(512)
        data[:3] = bytes((1, 16, 2))
        struct.pack_into('<4I', data, 128, 100000, 1, 960, 646)
        struct.pack_into('<4I', data, 144, 110000, 27, 960, 646)
        drop, discard = diagnostics.decode_trace(data)['events']
        self.assertEqual(drop, dict(time_us_wrapped=100000, kind='drop', a=960, b=646))
        self.assertEqual(discard, dict(time_us_wrapped=110000, kind='encoder_discard',
                                       a=960, b=646, discarded_frames=960, unsent_bytes=646))

    def test_trace_layout_and_bounds(self):
        data = bytearray(512)
        data[:3] = bytes((1, 16, 6))
        struct.pack_into('<I', data, 32 + 22*4, 2)
        struct.pack_into('<4I', data, 128, 1234, 6, 42, 0)
        struct.pack_into('<4I', data, 144, 71300, 10, 70, 7)
        struct.pack_into('<4I', data, 160, 72000, 255, 3, 4)
        struct.pack_into('<4I', data, 176, 80000, 12, 5, 9600)
        struct.pack_into('<4I', data, 192, 90000, 13, 192, 3888)
        struct.pack_into('<4I', data, 208, 100000, 14, 20000, 24000)
        decoded = diagnostics.decode_trace(data)
        self.assertIsNone(decoded['usb_timeline_recovery'])  # Older firmware left bytes 28..31 zero.
        self.assertEqual(decoded['stats']['usb_alternate_setting'], 2)
        self.assertEqual(decoded['events'][0]['kind'], 'controller_flush')
        self.assertEqual(decoded['events'][1], dict(time_us_wrapped=71300,
                         kind='airpods_credit_gap', a=70, b=7, gap_ms=70, completed_acl_packets=7))
        self.assertEqual(decoded['events'][2]['kind'], 255)
        self.assertEqual(decoded['events'][3], dict(time_us_wrapped=80000,
                         kind='usb_rtp_skip', a=5, b=9600, skipped_rtp_numbers=5, rtp_timestamp=9600))
        self.assertEqual(decoded['events'][4], dict(time_us_wrapped=90000,
                         kind='usb_duplex_catchup', a=192, b=3888,
                         already_dropped_usb_frames=192, pre_catchup_debt_frames=3888))
        self.assertEqual(decoded['events'][5], dict(time_us_wrapped=100000,
                         kind='usb_phase_deficit', a=20000, b=24000,
                         accepted_audio_deficit_us=20000, over_budget_us=24000))
        for bad in (data[:-1], bytes(512)):
            with self.assertRaises(RuntimeError):
                diagnostics.decode_trace(bad)
        data[2] = 25
        with self.assertRaises(RuntimeError):
            diagnostics.decode_trace(data)

    def test_incident_retains_radio_counters_and_shared_event_format(self):
        events = b''.join(struct.pack('<4I', *event) for event in (
            (0xfffffffe, 26, 0, 3168), (0xffffffff, 25, 0x00070700, 90),
            (0, 28, 0x7fff0042, 0x0006ffff), (1, 28, 0x80000043, 0x00070000),
            (3, 26, 3, 47), (5, 24, 0, 0)))
        data = struct.pack('<4BI', 1, 16, 6, 0, 0xffffffff) + events
        incident = diagnostics.decode_incident(data)
        self.assertEqual(incident['incident_serial'], 0xffffffff)
        trim, queue, blocked, grant, fallback, begin = incident['events']
        self.assertEqual(trim['skipped_source_frames'], 3168)
        self.assertEqual(queue['free_acl_slots'], 0)
        self.assertEqual(blocked['time_us_wrapped'], 0)
        self.assertTrue(blocked['bus_pending'])
        self.assertEqual(blocked['bus_pending_age_ms'], 16383)
        self.assertEqual(blocked['transport_blocked_mod_65536'], 66)
        self.assertEqual(blocked['bus_committed_mod_65536'], 65535)
        self.assertEqual(blocked['airpods_flushes_mod_65536'], 6)
        self.assertFalse(blocked['first_returning_grant'])
        self.assertTrue(grant['first_returning_grant'])
        self.assertFalse(grant['bus_pending'])
        self.assertIsNone(grant['bus_pending_age_ms'])
        self.assertEqual(grant['bus_committed_mod_65536'], 0)
        self.assertEqual(grant['airpods_flushes_mod_65536'], 7)
        self.assertEqual(fallback['stage'], 'fallback')
        self.assertEqual(begin['stage'], 'begin')
        trace = bytearray(512)
        trace[:4] = data[:4]
        trace[128:128+len(events)] = events
        self.assertEqual(diagnostics.decode_trace(trace)['events'], incident['events'])

        device = FakeHid(data)
        with patch.object(sys, 'argv', ['audio_diagnostics.py', '--incident']), \
                patch.object(diagnostics, 'Hid', return_value=device), patch.object(FakeHid, 'close', create=True), \
                patch('builtins.print') as output:
            diagnostics.main()
            output.assert_called_once()
            self.assertEqual(json.loads(output.call_args.args[0])['events'], incident['events'])
        self.assertEqual([x[22:24] for x in device.writes if x[7] == 7], [bytes((11, 4))])

    def test_incident_validates_count_and_variable_length(self):
        empty = bytes((1, 16, 0, 0, 0, 0, 0, 0))
        self.assertEqual(diagnostics.decode_incident(empty), dict(incident_serial=0, events=[]))
        full = bytes((1, 16, 10)) + bytes(165)
        self.assertEqual(len(diagnostics.decode_incident(full)['events']), 10)
        for invalid in (b'', empty[:-1], empty+b'x', bytes(8), bytes((1, 12))+bytes(6),
                        bytes((1, 16, 0, 1))+bytes(4), full[:-1], bytes((1, 16, 11))+bytes(181)):
            with self.assertRaises(RuntimeError):
                diagnostics.decode_incident(invalid)

    def test_radio_study_preserves_order_and_wrapped_credit_interval(self):
        complete = struct.pack('<6I16H8B', 0xffff0000, 3, 0xfffe0000, 0, 1010, 700,
                               *range(101, 117), 0x7b, 0, 8, 8, 1, 1, 2, 0)
        closed = struct.pack('<6I16H8B', 1024, 4, 0, 55, 87, 0xffffffff,
                             *([0xffff]*16), 5, 2, 8, 6, 255, 255, 255, 255)
        data = struct.pack('<4BI', 1, 64, 2, 1, 0xffffffff) + complete + closed
        result = diagnostics.decode_radio_study(data)
        self.assertEqual(result['variant'], 'test_priority')
        self.assertEqual(result['radio_study_serial'], 0xffffffff)
        first, second = result['records']
        self.assertEqual(first, dict(
            trigger_us_wrapped=0xffff0000, link_epoch=3, last_credit_us_wrapped=0xfffe0000,
            first_return_us_wrapped=0, credit_age_us_at_trigger=65536, trigger_to_return_us=65536,
            credit_gap_us=131072, max_poll_gap_us=1010, last_poll_age_us_at_trigger=700,
            wait_ms_at_trigger=101, tx_backlog_bytes_at_trigger=102, rx_backlog_bytes_at_trigger=103,
            tx_peak_bytes=104, rx_peak_bytes=105, tx_consumed_bytes=106, polls=107, empty_reads=108,
            airpods_rx_acl=109, other_rx=110, tx_airpods_acl=111, first_returned_slots=112,
            flushes=113, mode_interval_slots=114, tx_backlog_bytes_at_return=115, rx_errors=116,
            last_credit_valid=True, returned=True, closed_before_return=False, mic=True, game=True,
            packet_buffer_reserved=True, invalid_index_observed=True, free_acl_slots=0,
            effective_acl_limit=8, airpods_outstanding_acl_packets=8, scan_confirmed=True,
            priority='high', mode=2, role='central'))
        self.assertTrue(second['closed_before_return'])
        self.assertFalse(second['returned'])
        self.assertEqual(second['credit_age_us_at_trigger'], 1024)
        self.assertEqual(second['polls'], 0xffff)
        for key in ('first_return_us_wrapped', 'credit_gap_us', 'trigger_to_return_us',
                    'last_poll_age_us_at_trigger', 'tx_backlog_bytes_at_trigger',
                    'rx_backlog_bytes_at_trigger', 'tx_backlog_bytes_at_return',
                    'scan_confirmed', 'priority', 'mode', 'role'):
            self.assertIsNone(second[key], key)

    def test_radio_study_rejects_malformed_records_and_masks_missing_credit(self):
        empty = bytes((1, 64)) + bytes(6)
        self.assertEqual(diagnostics.decode_radio_study(empty),
                         dict(radio_study_serial=0, variant='ordinary', records=[]))
        data = bytearray(struct.pack('<4BI6I', 1, 64, 1, 0, 1, 17, 8, 7, 42, 0, 0)
                         + bytes(32) + bytes((2, 1, 8, 7, 0, 0, 0, 1)))
        r = diagnostics.decode_radio_study(data)['records'][0]
        self.assertFalse(r['last_credit_valid'])
        self.assertIsNone(r['last_credit_us_wrapped'])
        self.assertIsNone(r['credit_age_us_at_trigger'])
        self.assertIsNone(r['credit_gap_us'])
        self.assertEqual(r['trigger_to_return_us'], 25)
        self.assertEqual((r['priority'], r['role'], r['scan_confirmed']), ('ordinary', 'peripheral', False))
        for bad in (b'', empty[:-1], data[:-1], data+b'x', bytes((1, 64, 8))+bytes(517)):
            with self.assertRaises(RuntimeError):
                diagnostics.decode_radio_study(bad)
        for index, value in ((0, 2), (1, 63), (2, 0), (3, 2), (64, 128), (68, 2), (69, 2), (71, 2)):
            bad = data.copy()
            bad[index] = value
            with self.assertRaises(RuntimeError):
                diagnostics.decode_radio_study(bad)

    def test_radio_study_one_shot_and_timed_only_read_selector_five(self):
        data = bytes((1, 64, 7)) + bytes(5 + 7*64)
        for extra, reads in (([], 1), (['--seconds', '2'], 2)):
            device = FakeHid(data)
            now = 0

            def advance(seconds):
                nonlocal now
                now += seconds

            with patch.object(sys, 'argv', ['audio_diagnostics.py', '--radio-study', *extra]), \
                    patch.object(diagnostics, 'Hid', return_value=device), patch.object(FakeHid, 'close', create=True), \
                    patch.object(diagnostics.time, 'monotonic', lambda: now), \
                    patch.object(diagnostics.time, 'sleep', advance), patch('builtins.print') as output:
                diagnostics.main()
            self.assertEqual(now, 0 if reads == 1 else 2)
            self.assertEqual(output.call_count, reads)
            self.assertEqual(len(json.loads(output.call_args.args[0])['records']), 7)
            self.assertEqual([x[22:24] for x in device.writes if x[7] == 7], [bytes((11, 5))]*reads)

    def test_radio_study_conflicts_before_opening_hid(self):
        for other in ('--legacy', '--inspect', '--phone', '--incident', '--radio', '--late-packet=arm'):
            with patch.object(sys, 'argv', ['audio_diagnostics.py', '--radio-study', other]), \
                    patch.object(diagnostics, 'Hid') as hid, patch.object(sys, 'stderr'), \
                    self.assertRaises(SystemExit) as error:
                diagnostics.main()
            self.assertEqual(error.exception.code, 2)
            hid.assert_not_called()

    def test_late_packet_snapshot(self):
        data = bytearray(76)
        data[:2] = bytes((1, 1))
        self.assertEqual(diagnostics.decode_late_packet(data), {'state': 'armed'})
        fake = FakeHid(data)
        self.assertEqual(diagnostics._transaction(fake, bytes((11, 2))), data)
        self.assertEqual(fake.writes[0][22:24], bytes((11, 2)))
        data[1] = 2
        struct.pack_into('<7I', data, 12, 0xfffff000, 0xfffff600, 0xfffff800, 0, 200, 26000, 26100)
        result = diagnostics.decode_late_packet(data)
        self.assertEqual(result['send_gap_us'], 30196)
        self.assertEqual(result['time_us_wrapped']['encode_finish'], 0)
        self.assertIsNone(result['time_us_wrapped']['bus_accepted'])
        data[52] = 1
        self.assertEqual(diagnostics.decode_late_packet(data)['time_us_wrapped']['bus_accepted'], 0)
        self.assertIsNone(diagnostics.decode_late_packet(data)['time_us_wrapped']['bus_committed'])
        data[52] = 3
        self.assertEqual(diagnostics.decode_late_packet(data)['time_us_wrapped']['bus_committed'], 0)
        data[52] = 2
        with self.assertRaises(RuntimeError):
            diagnostics.decode_late_packet(data)

    def test_usb_recovery_extension(self):
        data = bytearray(512)
        data[:2] = bytes((1, 16))
        data[28] = 0x80
        empty = diagnostics.decode_trace(data)['usb_timeline_recovery']
        self.assertEqual(empty['last_reasons'], [])
        self.assertFalse(any(empty['counts_mod_256'].values()))
        data[28:32] = bytes((0x85, 255, 2, 0))
        self.assertEqual(diagnostics.decode_trace(data)['usb_timeline_recovery'], {
            'last_reasons': ['usb_pcm_drop', 'stale_send'],
            'counts_mod_256': {'usb_pcm_drop': 255, 'deadline_debt': 2, 'stale_send': 0},
        })

    def test_pinned_usb_recovery_decision(self):
        data = bytearray(512)
        data[:4] = bytes((1, 16, 23, 1))
        data[28] = 0x80
        self.assertIsNone(diagnostics.decode_trace(data)['usb_timeline_recovery']['decision'])
        data[28] = 0x81
        struct.pack_into('<I4H4B', data, 496, 0, 4800, 3552, 11, 480, 55, 42, 2, 0xC6)
        result = diagnostics.decode_trace(data)
        self.assertEqual(len(result['events']), 23)
        self.assertEqual(result['usb_timeline_recovery']['decision'],
                         dict(time_us_wrapped=0, retained_pcm_frames=4800, due_frames=3552,
                              already_dropped_frames=11, trim_credit_frames=480,
                              last_accepted_submit_age_ms=55, queued_packet_age_ms=42,
                              packet_state='waiting_for_grant', game_phase=6, game_requested=True,
                              adjusting=True))
        data[508:511] = bytes((254, 255, 0))
        decision = diagnostics.decode_trace(data)['usb_timeline_recovery']['decision']
        self.assertEqual(decision['last_accepted_submit_age_ms'], 254)
        self.assertIsNone(decision['queued_packet_age_ms'])
        data[2] = 24
        with self.assertRaises(RuntimeError):
            diagnostics.decode_trace(data)
        data[3] = 0  # Old firmware can legitimately fill all 24 slots.
        self.assertEqual(len(diagnostics.decode_trace(data)['events']), 24)

    def test_retained_usb_restart_and_missing_observations(self):
        data = bytearray(512)
        data[:4] = bytes((1, 16, 21, 3))
        struct.pack_into('<4I', data, 128, 123, 24, 6, 124)
        struct.pack_into('<4I', data, 144, 124, 24, 7, 126)
        struct.pack_into('<I', data, 464, 0xfffffff0)
        for i, ms in enumerate((120, 122, 123, 583, 700, 124, 65535)):
            struct.pack_into('<HH', data, 468 + 4*i, ms, 7)
        result = diagnostics.decode_trace(data)
        snap = result['usb_automatic_restart']
        self.assertEqual(snap['time_us_wrapped'], 0xfffffff0)
        self.assertEqual(snap['stages']['start_accepted'], dict(elapsed_ms=583, controller_flushes=7))
        self.assertEqual(snap['stages']['start_dispatch_observed']['elapsed_ms'], 124)
        self.assertNotIn('packet_buffer_free_observed', snap['stages'])
        self.assertEqual(result['events'][0]['stage'], 'start_dispatch_observed')
        self.assertEqual(result['events'][1]['stage'], 'packet_buffer_free_observed')
        for count, flags in ((22, 3), (21, 2)):
            data[2:4] = bytes((count, flags))
            with self.assertRaises(RuntimeError):
                diagnostics.decode_trace(data)
        data[2:4] = bytes((23, 1))
        self.assertNotIn('usb_automatic_restart', diagnostics.decode_trace(data))

    def test_profiling_restores_game_mode_after_capture_failure(self):
        original = dict(game_requested=True, audio_flags=10,
                        trace=dict(stats=dict(ble_scan_requested=1)))
        with patch.object(sys, 'argv', ['audio_profile.py', '--game', 'off', '--output', 'capture.jsonl']), \
             patch.object(profile, 'Hid') as hid, \
             patch.object(profile, 'sample', side_effect=[original, RuntimeError('lost USB'), original]), \
             patch.object(profile, '_transaction') as transact, patch('builtins.open', mock_open()):
            hid.return_value.get.return_value = FakeHid(b'').get(2)
            with self.assertRaisesRegex(RuntimeError, 'lost USB'):
                profile.main()
            self.assertEqual([call.args[1] for call in transact.call_args_list], [bytes((4, 0)), bytes((4, 1))])
            hid.return_value.close.assert_called_once()

    def test_sample_rejects_mixed_sessions(self):
        def replace(device, payload, generation, operation):
            self.assertEqual((payload, generation), (bytes([9]), 42))
            device.generation = 43
            return bytes([1]) + bytes(19)

        with patch.object(diagnostics, '_rpc_locked', side_effect=replace) as tx:
            with self.assertRaises(diagnostics.SessionChanged):
                diagnostics.sample(FakeHid(b''))
            self.assertEqual(1, tx.call_count)

    def test_profile_writes_and_recovery_stay_on_original_connection(self):
        for command in (4, 12):
            for fault in ('reconnect', 'commit_timeout', 'unchanged_timeout', 'busy', 'restore_ignored', 'restore_timeout'):
                with self.subTest(command=command, fault=fault):
                    f = FakeHid(b'')
                    f.enabled = True
                    changes = []

                    def rpc(device, payload, generation, operation):
                        self.assertEqual(42, generation)
                        if payload == bytes([9]):
                            data = bytearray(20)
                            data[0], data[12] = 1, f.enabled
                            return data
                        if payload == bytes([5]):
                            return bytes([1]) + bytes(63)
                        if payload == bytes([11]):
                            data = bytearray(512)
                            data[:2] = bytes([1, 16])
                            data[32 + 4 * diagnostics.TRACE_STATS.index('ble_scan_requested')] = f.enabled
                            return data
                        self.assertEqual(payload[0], command)
                        changes.append((generation, payload[1]))
                        if fault == 'busy':
                            raise diagnostics.RequestRejected(2)
                        if fault == 'reconnect':
                            f.generation += 1
                        if fault != 'unchanged_timeout' and not (fault == 'restore_ignored' and payload[1]):
                            f.enabled = bool(payload[1])
                        if (payload[1] and fault == 'restore_timeout') or (
                                not payload[1] and fault in ('unchanged_timeout', 'commit_timeout')):
                            raise TimeoutError('no reply')
                        return b''

                    args = SimpleNamespace(game='off' if command == 4 else None,
                                           scan='off' if command == 12 else None, seconds=1)
                    events = []
                    error = {'busy': diagnostics.RequestRejected, 'reconnect': diagnostics.SessionChanged,
                             'restore_ignored': RuntimeError}.get(fault, TimeoutError)
                    with patch.object(diagnostics, '_rpc_locked', side_effect=rpc), \
                         patch.object(profile.time, 'monotonic', side_effect=[0, 0, 0, 1, 1]), \
                         patch.object(profile.time, 'sleep'), patch('sys.stderr') as err:
                        if fault == 'restore_timeout':
                            profile.capture(f, args, events.append)
                        else:
                            with self.assertRaises(error):
                                profile.capture(f, args, events.append)
                    repaired = fault in ('commit_timeout', 'restore_ignored', 'restore_timeout')
                    self.assertEqual([(42, 0)] + ([(42, 1)] if repaired else []), changes)
                    self.assertEqual(fault.endswith('timeout'), any(e.get('event') == 'restored' for e in events))
                    self.assertEqual(fault in ('reconnect', 'restore_ignored'), err.write.called)

    def test_phone_counters_and_invalid_layouts(self):
        data = bytearray((1, 3, 0xff, 12)) + bytearray(48)
        values = list(range(12))
        values[9] = 1
        struct.pack_into('<12I', data, 4, *values)
        decoded = diagnostics.decode_phone(data)
        self.assertEqual(decoded['submit_failures'], 3)
        self.assertEqual(decoded['queued_packets'], 8)
        self.assertEqual(decoded['max_decode_us'], 11)
        self.assertEqual(decoded['flags'], 0xff)
        for bad in (data[:-1], bytes(52), bytearray((1, 4, 0, 12)) + data[4:]):
            with self.assertRaises(RuntimeError):
                diagnostics.decode_phone(bad)
        struct.pack_into('<I', data, 40, 2)
        with self.assertRaises(RuntimeError):
            diagnostics.decode_phone(data)

    def test_phone_feature_is_read_only(self):
        with patch.object(diagnostics, '_transaction', return_value=b'phone') as transact:
            self.assertEqual(diagnostics.feature(None, 15), b'phone')
            transact.assert_called_once_with(None, b'\x0f', None)
        with self.assertRaises(ValueError):
            diagnostics.feature(None, 16)

    def test_phone_v2_gaps_and_pagination(self):
        data = bytearray((2, 3, 0xff, 15)) + bytearray(60)
        values = list(range(15))
        values[9] = 1
        struct.pack_into('<15I', data, 4, *values)
        decoded = diagnostics.decode_phone(data)
        self.assertEqual(decoded['max_media_gap_ms'], 12)
        self.assertEqual(decoded['max_pcm_gap_ms'], 13)
        self.assertEqual(decoded['timestamp_discontinuities'], 14)
        self.assertEqual(diagnostics.feature(FakeHid(data), 15), data)
        for bad in (b'', data[:-1], bytearray((1, 3, 0xff, 15)) + data[4:],
                    bytearray((2, 3, 0xff, 12)) + data[4:],
                    bytearray((2, 4, 0xff, 15)) + data[4:]):
            with self.assertRaises(RuntimeError):
                diagnostics.decode_phone(bad)
        struct.pack_into('<I', data, 40, 2)
        with self.assertRaises(RuntimeError):
            diagnostics.decode_phone(data)

    def test_phone_capture_handles_older_firmware(self):
        audio, perf = bytearray(20), bytearray(64)
        audio[0] = perf[0] = 1
        def read(_device, command, generation):
            self.assertEqual(generation, 42)
            if command == 15:
                raise diagnostics.Unsupported('Old firmware')
            return {9: audio, 5: perf}[command]
        with patch.object(diagnostics, 'feature', side_effect=read):
            result = diagnostics.sample(FakeHid(b""), trace=False, phone=True)
        self.assertIs(result['phone_supported'], False)
