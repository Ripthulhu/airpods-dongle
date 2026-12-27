"""Exercise the CLI against two private Win32 byte pipes, without a daemon or USB."""
import json
import pathlib
import sys
import threading
import unittest
import uuid
from concurrent.futures import ThreadPoolExecutor
from unittest.mock import patch

if sys.platform == 'win32':
    import _winapi

    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
    import airpods_stems as stems


PAIR = '001122334455'
STATE = {'event': 'state', 'dongle': {
    'present': True, 'selected': True, 'ambiguous': False, 'serial': 'TEST',
    'session': 9007199254740993, 'generation': 7, 'pair_token': 13, 'paired_device_id': PAIR,
}}


def preferences(value):
    return {'event': 'companion_preferences', 'preferences': {
        'device_id': PAIR, 'local_call_consent': False, 'peer_prefs': False, 'peer_calls': False,
        'error': None, 'records': [{'key': 'stem_shortcuts', 'value': value, 'origin': 'pc',
                                    'rev': '0000000000000001'}],
    }}


@unittest.skipUnless(sys.platform == 'win32', 'requires Windows named pipes')
class StemPipes(unittest.TestCase):
    def setUp(self):
        prefix = r'\\.\pipe\stem-test-' + uuid.uuid4().hex + '-'
        self.names = {}
        self.handles = {}
        for suffix in ('events', 'cmds'):
            name = prefix + suffix
            self.names[r'\\.\pipe\NTPodsDongle-' + suffix] = name
            # Same duplex, blocking byte pipes as ipc_server.rs. Reject remote clients.
            handle = _winapi.CreateNamedPipe(
                name, _winapi.PIPE_ACCESS_DUPLEX | _winapi.FILE_FLAG_FIRST_PIPE_INSTANCE,
                _winapi.PIPE_WAIT | 0x08, 1, 4096, 4096, 0, 0)
            self.addCleanup(_winapi.CloseHandle, handle)
            self.handles[suffix] = handle

    def send(self, *events):
        data = b''.join(json.dumps(event).encode() + b'\n' for event in events)
        self.assertEqual(_winapi.WriteFile(self.handles['events'], data), (len(data), 0))

    def command(self):
        line = bytearray()
        while b'\n' not in line:
            data, error = _winapi.ReadFile(self.handles['cmds'], 4096)
            self.assertEqual(error, 0)
            self.assertTrue(data)
            line.extend(data)
            self.assertLessEqual(len(line), 16384)
        self.assertTrue(line.endswith(b'\n'))
        return json.loads(line)

    def exercise(self, left):
        connected = threading.Event()
        opened = set()

        def private_open(path, *args, **kwargs):
            # Only the two expected paths can reach open, always under the unique prefix.
            stream = open(self.names[path], *args, **kwargs)
            opened.add(path)
            if len(opened) == 2:
                connected.set()
            return stream

        with patch.object(stems, 'open', private_open, create=True), ThreadPoolExecutor(1) as pool:
            result = pool.submit(stems.ntpods, 'TEST', left, None)
            self.assertTrue(connected.wait(3))
            self.send(STATE)
            self.assertEqual(self.command(), {'cmd': 'companion_status'})
            self.send(preferences('hearing_aid_left'))
            if left:
                cmd = self.command()
                request_id = cmd['request_id']
                self.assertIs(type(request_id), int)
                self.assertTrue(0 < request_id < 2**64)
                self.assertEqual(cmd, {'cmd': 'companion_set_preference', 'key': 'stem_shortcuts',
                                       'value': 'previous_conversation', 'device_id': PAIR,
                                       'request_id': request_id})
                # apply_local broadcasts a receipt then publishes the updated snapshot.
                self.send({'event': 'command_result', 'command': 'companion_set_preference',
                           'ok': True, 'request_id': request_id, 'message': 'Local preference saved.'},
                          preferences('previous_conversation'))
            return result.result(timeout=6)

    def test_query(self):
        self.assertEqual(self.exercise(None), ('hearing-aid', 'conversation-awareness'))

    def test_save_left_preserves_right(self):
        self.assertEqual(self.exercise('previous'), ('previous', 'conversation-awareness'))
