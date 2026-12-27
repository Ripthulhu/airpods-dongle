import contextlib
import io
import itertools
import pathlib
import struct
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
import airpods
import airpods_stems as stems
from audio_diagnostics import RequestRejected


def packet(flags=3, event=0, bud=0, owner=0, seq=0, age=0, session=42):
    return struct.pack('<4BIIIH', 1, flags, event, bud, session, owner, seq, age)


def state(**changes):
    return {'event': 'state', 'dongle': dict(dict(present=True, serial='PC', selected=True,
            session=5, generation=2, pair_token=8, paired_device_id='123456789abc'), **changes)}


def prefs(value):
    rows = [] if not value else [dict(key=stems.KEY, value=value, origin='pc')]
    return {'event': 'companion_preferences', 'preferences': dict(device_id='123456789abc', records=rows)}


class StemAssignments(unittest.TestCase):
    def test_roundtrip_all_mappings_and_edit_only_one_side(self):
        for left, right in itertools.product(stems.ACTIONS, repeat=2):
            pair = left, right
            saved = prefs(stems.MAPPINGS[pair])
            self.assertEqual(stems.configure([state(), saved], Mock(), 'PC', None, None), pair)
        self.assertEqual(len(set(stems.MAPPINGS.values())), 9)
        writes = []
        def events():
            yield state()
            yield prefs('hearing_aid_left')
            self.assertEqual(writes[-1]['value'], 'previous_conversation')
            yield dict(event='command_result', request_id=writes[-1]['request_id'],
                       command='companion_set_preference', ok=True)
            yield prefs('previous_conversation')
        self.assertEqual(stems.configure(events(), writes.append, 'PC', 'previous', None),
                         (stems.PREVIOUS, stems.CONVERSATION))
        self.assertEqual(len(writes), 2)

    def test_stale_selection_and_unconfirmed_save_never_report_success(self):
        for stream in ([state(ambiguous=True)], [state(serial='other')], [state(), state(generation=4)],
                       [state(), prefs('future')], [state(), prefs(None), prefs('hearing_aid_left')]):
            with self.assertRaises(RuntimeError):
                stems.configure(stream, Mock(), 'PC', stems.HEARING, stems.CONVERSATION)

    def test_unavailable_preferences_cannot_reset_the_other_side(self):
        broken = prefs(None)
        broken['preferences']['error'] = 'unavailable'
        writes = []
        with self.assertRaises(RuntimeError):
            stems.configure([state(), broken], writes.append, 'PC', stems.HEARING, None)
        self.assertEqual(writes, [{'cmd': 'companion_status'}])

    def test_one_shot_uses_ntpods_without_opening_usb(self):
        with patch.object(airpods, 'Hid') as hid, patch.object(stems, 'ntpods',
                return_value=(stems.HEARING, stems.CONVERSATION)) as ipc, contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(0, airpods.main(['--serial', 'PC', 'stems', '--right', stems.CONVERSATION]))
            ipc.assert_called_once_with('PC', None, stems.CONVERSATION)
            hid.assert_not_called()

    def test_malformed_or_stale_presses(self):
        valid = packet(15, 7, 1, 23, 9)
        for reply in (valid[:-1], packet(15, 7, 1, 23, 9, 1500), packet(15, 7, 1, 23, 9, session=43),
                      packet(15, 7, 3, 23, 9), packet(15, 7, 1, 23, 0), packet(15, 7, 1, 22, 9),
                      packet(7, 7, 1, 23, 9), packet(31, 7, 1, 23, 9)):
            with patch.object(stems, 'typed_request', return_value=reply), self.assertRaises(RuntimeError):
                stems.exchange(Mock(), 'renew', 42, 23)

    def play(self, replies, pair, expected=KeyboardInterrupt, *, ca_available=True):
        self.sent = []
        client = Mock()
        client.read.return_value = {40: (30, 8, 2)} if ca_available else {}
        def send(device, payload, generation):
            self.sent.append(payload)
            reply = replies.pop(0)
            if isinstance(reply, BaseException):
                raise reply
            return reply
        with patch.object(stems.secrets, 'randbits', side_effect=[23, 27]), patch.object(stems.time, 'sleep'), \
                patch.object(stems, 'typed_request', side_effect=send), contextlib.redirect_stdout(io.StringIO()), \
                self.assertRaises(expected):
            stems.listen(client, pair)
        self.assertFalse(replies)

    def test_previous_consumption_and_exit(self):
        self.play([packet(), packet(15, 7, 1, 23, 8), packet(), KeyboardInterrupt(), packet()],
                  (stems.PREVIOUS, stems.HEARING))
        self.assertEqual(self.sent[2], struct.pack('<BBIII', 35, 3, 42, 23, 8))
        self.assertEqual(self.sent[-1], struct.pack('<BBIII', 35, 2, 42, 23, 0))

    def test_unknown_hearing_does_not_stop_conversation_shortcut(self):
        left = packet(15, 7, 1, 23, 8)
        right = packet(15, 7, 2, 23, 9)
        with patch.object(stems, 'HearingSettings') as hearing, contextlib.redirect_stderr(io.StringIO()):
            hearing.return_value.set.side_effect = stems.HearingReportsPending('unknown')
            self.play([packet(), left, right, right, b'', KeyboardInterrupt(), packet()],
                      (stems.HEARING, stems.CONVERSATION))
            hearing.return_value.set.assert_called_once()
        self.assertEqual(self.sent[2], struct.pack('<BBIII', 35, 1, 42, 23, 8))
        self.assertEqual(self.sent[4], struct.pack('<BBI', 1, 40, 1))

    def test_missing_conversation_report_does_not_stop_previous(self):
        left = packet(15, 7, 1, 23, 8)
        right = packet(15, 7, 2, 23, 9)
        with contextlib.redirect_stderr(io.StringIO()):
            self.play([packet(), left, right, packet(), KeyboardInterrupt(), packet()],
                      (stems.CONVERSATION, stems.PREVIOUS), ca_available=False)
        self.assertEqual(self.sent[2], struct.pack('<BBIII', 35, 1, 42, 23, 8))
        self.assertEqual(self.sent[3], struct.pack('<BBIII', 35, 3, 42, 23, 9))

    def test_no_retry_after_lost_previous_receipt_or_changed_head(self):
        for reply, pair in ((OSError(), (stems.PREVIOUS, stems.HEARING)),
                            (packet(15, 7, 2, 23, 11), (stems.CONVERSATION, stems.HEARING))):
            self.play([packet(), packet(15, 7, 1, 23, 9), reply, packet()], pair, (RuntimeError, OSError))
            self.assertEqual(len(self.sent), 4)
            self.assertEqual(self.sent[-1][1], 2)

    def test_handoff_clears_ack_and_silent_toggle_history(self):
        first = packet(15, 7, 2, 23, 9)
        second = packet(15, 7, 2, 23, 10)
        returned = packet(15, 7, 2, 27, 11)
        self.play([packet(), first, first, b'', second, second, b'', RequestRejected(2),
                   packet(1), packet(), returned, returned, b'', KeyboardInterrupt(), packet()],
                  (stems.PREVIOUS, stems.CONVERSATION))
        self.assertEqual([msg[2] for msg in self.sent if msg[0] == 1], [1, 2, 1])
        self.assertEqual(self.sent[10], struct.pack('<BBIII', 35, 1, 42, 27, 0))
        self.assertEqual(self.sent[-1], struct.pack('<BBIII', 35, 2, 42, 27, 0))

    def test_handoff_during_prewrite_check_drops_only_that_press(self):
        first = packet(15, 7, 1, 23, 8)
        returned = packet(15, 7, 2, 27, 9)
        with contextlib.redirect_stderr(io.StringIO()):
            self.play([packet(), first, RequestRejected(2), RequestRejected(2),
                       packet(1), packet(), returned, packet(), KeyboardInterrupt(), packet()],
                      (stems.CONVERSATION, stems.PREVIOUS))
        self.assertTrue(all(msg[0] == 35 for msg in self.sent))
        self.assertEqual(self.sent[3], struct.pack('<BBIII', 35, 1, 42, 23, 8))
        self.assertEqual(self.sent[7], struct.pack('<BBIII', 35, 3, 42, 27, 9))
