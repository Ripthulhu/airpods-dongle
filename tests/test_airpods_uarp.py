import collections
import io
import pathlib
import struct
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
import airpods_uarp as u


OLD = (8, 1, 41, 0)
TARGET = (9, 1, 47, 0)
ZERO = (0, 0, 0, 0)


def image():
    size = 2000
    header = struct.pack('>11I', 3, 44, size, *TARGET, 0, 0, 44, 40)
    row = struct.pack('>2I16x4I', 40, 0x46544142, 0, 0, 84, size - 84)
    return io.BytesIO(header + row + bytes((i % 251 for i in range(size - 84))) + b'external trailer')


def frame(route, kind, body=b''):
    msg = struct.pack('>3H', kind, len(body), 41) + body
    if route:
        msg = struct.pack('>4H', 0x1b, len(msg) + 2, 39, route) + msg
    return bytes.fromhex('04 00 04 00 4f 00') + struct.pack('<H', len(msg)) + msg


class Fixture:
    def __init__(self):
        self.routes = {0: 'A3064', 9: 'A3063', 17: 'A3122'}
        self.state = {model: (OLD, ZERO) for model in self.routes.values()}
        self.protocol = {0: (0, 6, 0), 9: (0, 5), 17: (0, 6)}
        self.queue = collections.deque()
        self.tx = []
        self.handles = {}
        self.announced = False
        self.now = 0
        self.fail_apply = None
        self.on_offer = self.range_after_offer
        self.on_range = self.processed_after_range
        self.apply_disposition = 1

    def send(self, raw):
        assert raw[:6] == bytes.fromhex('04 00 04 00 4f 00')
        assert struct.unpack_from('<H', raw, 6)[0] == len(raw) - 8
        kind, length, seq = struct.unpack_from('>3H', raw, 8)
        assert length == len(raw) - 14 and seq
        route, body = 0, raw[14:]
        if kind == 0x1b:
            route, kind, length, seq = struct.unpack_from('>4H', body)
            body = body[8:]
            assert length == len(body) and seq
        self.tx.append((route, kind, body))
        if kind == 0:
            self.queue.append(frame(route, 0))
            if route == 0 and not self.announced:
                self.announced = True
                for child in reversed([n for n in self.routes if n]):
                    self.queue.append(frame(0, 0x17, struct.pack('>H', child)))
        elif kind == 1:
            assert body == b'\x00\x07'
            vals = self.protocol[route]
            self.queue.append(frame(route, 2, struct.pack('>' + 'H' * len(vals), *vals)))
        elif kind == 0xffff:
            assert body == u.MODEL_QUERY
            self.queue.append(frame(route, kind, u.MODEL_REPLY + self.routes[route].encode()))
        elif kind == 3:
            prop = int.from_bytes(body, 'big')
            value = self.state[self.routes[route]][prop - 5]
            self.queue.append(frame(route, 4, struct.pack('>H6I', 0, prop, 16, *value)))
        elif kind == 5:
            tag, flag, handle, *info = struct.unpack('>IHH5IH', body)
            assert (tag, flag) == (0, 1) and handle and info == [*TARGET, 2000, 1]
            self.handles[route] = handle
            self.on_offer(route, handle)
        elif kind == 7:
            self.on_range(route, body)
        elif kind == 0x0a:
            if self.fail_apply == route:
                raise RuntimeError('link closed after write')
            self.queue.append(frame(route, 0x0b, struct.pack('>HH', 0, self.apply_disposition)))

    def range_after_offer(self, route, handle):
        self.queue.append(frame(route, 6, struct.pack('>HIH', handle, 95, 1024)))

    def processed_after_range(self, route, body):
        handle = self.handles[route]
        self.queue.append(frame(route, 9, struct.pack('>HH', handle, 1)))

    def receive(self, timeout):
        if self.queue:
            return self.queue.popleft()
        self.now += timeout
        return None

    def writes(self, kind):
        return [(route, body) for route, typ, body in self.tx if typ == kind]

    def clock(self):
        return patch.object(u.time, 'monotonic', side_effect=lambda: self.now)


class UarpTests(unittest.TestCase):
    def test_inventory_and_verify_distinguish_active_staged_and_case(self):
        for verify in (True, False):
            f = Fixture()
            f.state['A3063'] = (OLD, TARGET)
            f.state['A3064'] = (TARGET, ZERO)
            with f.clock():
                session = u.UarpSession(f)
                result = session.verify('9B47') if verify else session.discover()
                with self.assertRaisesRegex(RuntimeError, 'fresh'):
                    session.discover()
            self.assertEqual('9B47', result['A3064'].active)
            self.assertIsNone(result['A3064'].staged)
            self.assertEqual('9B47', result['A3063'].staged)
            self.assertEqual('8B41', result['A3063'].active)
            self.assertEqual('verified' if verify else 'discovered', result['A3064'].phase)
            self.assertEqual('not-active' if verify else 'discovered', result['A3063'].phase)
            self.assertFalse(f.writes(5) or f.writes(7) or f.writes(0x0a))

    def test_install_both_verified_earbuds_never_offers_case(self):
        f = Fixture()
        marked = []
        def before(model):
            self.assertNotIn((next(r for r, m in f.routes.items() if m == model), b''), f.writes(0x0a))
            marked.append(model)
        with f.clock():
            result = u.UarpSession(f).install(image(), '9B47', before_apply=before)
        self.assertEqual(u.BUDS, set(marked))
        self.assertEqual({0, 9}, set(f.handles))
        self.assertEqual(2, len(set(f.handles.values())))
        self.assertEqual({'accepted'}, {result[m].phase for m in marked})
        for route, body in f.writes(7):
            status, handle, offset, requested, count = struct.unpack_from('>HHIHH', body)
            self.assertEqual((0, f.handles[route], 95, 1024, 971), (status, handle, offset, requested, count))
            self.assertEqual(image().getvalue()[95:95+971], body[12:])
        self.assertEqual('8B41', result['A3064'].active)  # Apply acknowledgement is not fresh readback.

    def test_pending_apply_is_never_replayed_and_other_bud_can_finish(self):
        f = Fixture()
        f.state['A3064'] = (OLD, TARGET)
        with f.clock():
            result = u.UarpSession(f).install(image(), '9B47', attempted_models=['A3064'])
        self.assertEqual('awaiting-readback', result['A3064'].phase)
        self.assertEqual('accepted', result['A3063'].phase)
        self.assertEqual({9}, set(f.handles))
        self.assertEqual([(9, b'')], f.writes(0x0a))
        self.assertFalse(any(route == 0 for route, _ in f.writes(7)))

    def test_smaller_negotiated_mtu_caps_each_routed_range(self):
        f = Fixture()
        f.tx_max = 672
        with f.clock():
            u.UarpSession(f).install(image(), '9B47')
        for route, body in f.writes(7):
            self.assertEqual(672, len(body) + (22 if route else 14))

    def test_fresh_staged_target_can_apply_once_and_link_loss_is_uncertain(self):
        f = Fixture()
        f.state['A3064'] = (OLD, TARGET)
        f.fail_apply = 0
        marked = []
        with f.clock():
            result = u.UarpSession(f).install(image(), '9B47', before_apply=marked.append)
        self.assertEqual(['A3064'], marked)
        self.assertEqual('awaiting-readback', result['A3064'].phase)
        self.assertEqual('interrupted', result['A3063'].phase)
        self.assertFalse(f.writes(5))
        self.assertEqual([(0, b'')], f.writes(0x0a))

    def test_declined_unsupported_protocol_missing_ear_or_duplicate_identity(self):
        for change in ('v4', 'v7', 'v6 nonzero extension', 'v5 extension', 'missing', 'duplicate', 'root-case'):
            f = Fixture()
            if change == 'missing':
                del f.routes[9]
            elif change == 'duplicate':
                f.routes[9] = f.routes[0]
            elif change == 'root-case':
                f.routes[0] = 'A3122'
            else:
                f.protocol[9] = {'v4': (0,4), 'v7': (0,7), 'v6 nonzero extension': (0,6,1),
                                 'v5 extension': (0,5,0)}[change]
            with self.subTest(change=change), f.clock(), self.assertRaises(RuntimeError):
                u.UarpSession(f).install(image(), '9B47')
            self.assertFalse(f.writes(5) or f.writes(0x0a))
        f = Fixture()
        del f.routes[9]
        with f.clock():
            self.assertNotIn('A3063', u.UarpSession(f).discover(timeout=4))

    def test_other_staged_or_newer_active_no_changes(self):
        for staged, phase in (((8,2,1,0), 'deferred'), (ZERO, 'declined')):
            f = Fixture()
            f.state['A3064'] = (TARGET, ZERO)
            f.state['A3063'] = (OLD if staged != ZERO else (10,0,1,0), staged)
            with f.clock():
                result = u.UarpSession(f).install(image(), '9B47')
            self.assertFalse(f.writes(5) or f.writes(0x0a))
            self.assertEqual('up-to-date', result['A3064'].phase)
            self.assertEqual(phase, result['A3063'].phase)

    def test_ranges_do_not_disclose_trailer_or_serve_another_handle(self):
        f = Fixture()
        f.state['A3063'] = (TARGET, ZERO)
        def requests(route, handle):
            f.queue.append(frame(route, 9, struct.pack('>HH', handle, 1)))  # Can't Apply before any served range.
            for h, off, length in ((handle ^ 1, 0, 4), (handle, 2000, 1), (handle, 0, 0), (handle, 1996, 16)):
                f.queue.append(frame(route, 6, struct.pack('>HIH', h, off, length)))
        f.on_offer = requests
        f.on_range = lambda route, body: f.processed_after_range(route, body) if body[:2] == b'\0\0' else None
        with f.clock():
            result = u.UarpSession(f).install(image(), '9B47')
        self.assertEqual('accepted', result['A3064'].phase)
        self.assertEqual([0x11, 4, 5, 0], [int.from_bytes(b[:2], 'big') for _, b in f.writes(7)])
        self.assertEqual(image().getvalue()[1996:2000], f.writes(7)[-1][1][12:])
        self.assertEqual(1, len(f.writes(0x0a)))

    def test_wrong_catalog_build_or_stale_session_never_sends_offer(self):
        f = Fixture()
        with f.clock(), self.assertRaises(ValueError):
            u.UarpSession(f).install(image(), '9B48')
        self.assertFalse(f.tx)
        f.on_offer = lambda r, h: f.queue.append(frame(0, 0))
        with f.clock(), self.assertRaisesRegex(RuntimeError, 'restarted'):
            u.UarpSession(f).install(image(), '9B47')
        self.assertFalse(f.writes(7) or f.writes(0x0a))


if __name__ == '__main__':
    unittest.main()
