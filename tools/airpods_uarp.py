# SPDX-License-Identifier: GPL-3.0-or-later
"""Earbud-only UARP v5/v6 update session adapted from the LibrePods updater.

The transport owns one bonded pair and control-link epoch. send() writes a whole
AACP frame or raises. receive(timeout) returns one frame, None on timeout, or
raises on disconnect. The caller opens a fresh transport for verification.
"""
from dataclasses import dataclass
import math
import secrets
import struct
import time

from airpods_catalog import MAX_PACKAGE, release_order


BUDS = frozenset(('A3063', 'A3064'))
CASE = 'A3122'
HEADER = bytes.fromhex('04 00 04 00 4f 00')
MODEL_QUERY = bytes.fromhex('bc 09 63 00 20 00 00 00 01')
MODEL_REPLY = bytes.fromhex('bc 09 63 00 21 00 00 00 00 00 00 00 01 00 00 00 05')
EMPTY = (0, 0, 0, 0)
SERVING = ('offered', 'transferring')
TERMINAL = ('up-to-date', 'accepted', 'deferred', 'declined', 'awaiting-readback')


@dataclass(frozen=True)
class Component:
    model: str
    route: int
    protocol: int
    active: str | None
    staged: str | None
    phase: str


def _build(version):
    if version is None:
        return None
    major, branch, revision, suffix = version
    if not (1 <= major <= 99 and branch < 26 and revision <= 99999 and suffix == 0):
        return None
    return f'{major}{chr(65 + branch)}{revision}'


@dataclass
class _Peer:
    route: int
    sequence: int = 0
    synced: bool = False
    protocol: int = 0
    supported: bool = False
    model: str = ''
    active: tuple | None = None
    staged: tuple | None = None
    phase: str = 'discovering'
    asset_id: int = 0
    served: bool = False

    def message(self, kind, body):
        self.sequence = self.sequence % 65535 + 1
        return struct.pack('>HHH', kind, len(body), self.sequence) + body


class _Image:
    """Slice the validated SuperBinary, excluding the ZIP distributor trailer."""
    def __init__(self, stream, catalog_build):
        release_order(catalog_build)
        stream.seek(0)
        header = stream.read(44)
        if len(header) != 44:
            raise ValueError('Incomplete verified firmware header')
        version, head, size, major, branch, revision, suffix, meta, meta_size, table, rows = struct.unpack('>11I', header)
        self.version = (major, branch, revision, suffix)
        if (version != 3 or head != 44 or _build(self.version) != catalog_build or
                not 44 <= size <= MAX_PACKAGE or stream.seek(0, 2) < size or
                meta + meta_size > size or table != 44 or not 40 <= rows <= 40 * 65535 or
                rows % 40 or table + rows > size):
            raise ValueError('Verified image does not match the selected catalog release')
        self.stream, self.size, self.count = stream, size, rows // 40

    def offer(self, asset_id):
        return struct.pack('>IHH5IH', 0, 1, asset_id, *self.version, self.size, self.count)

    def read(self, offset, length):
        self.stream.seek(offset)
        chunk = self.stream.read(length)
        if len(chunk) != length:
            raise OSError('Verified firmware is no longer readable')
        return chunk


def _unpack_message(data):
    if len(data) >= 6:
        kind, size, _sequence = struct.unpack_from('>HHH', data)
        if size == len(data) - 6:
            return kind, data[6:]
    return None


class _LinkChanged(RuntimeError):
    pass


class UarpSession:
    def __init__(self, transport):
        self.transport = transport
        self.peers = {0: _Peer(0)}
        self.started = False
        self.image = None
        self.attempted = set()
        self.before_apply = None
        self._last_progress = 0

    def _send(self, peer, kind, body=b''):
        message = peer.message(kind, body)
        if peer.route:
            message = self.peers[0].message(0x1b, struct.pack('>H', peer.route) + message)
        try:
            sent = self.transport.send(HEADER + struct.pack('<H', len(message)) + message)
        except (OSError, RuntimeError) as error:
            raise _LinkChanged('Dongle update transport stopped during send') from error
        if sent is False:
            raise _LinkChanged('Dongle rejected the updater frame')

    def _receive(self, timeout):
        try:
            return self.transport.receive(timeout)
        except (OSError, RuntimeError) as error:
            raise _LinkChanged('Dongle update transport stopped during receive') from error

    def _read_missing(self, peer):
        if not peer.synced:
            self._send(peer, 0)
        elif not peer.protocol:
            self._send(peer, 1, struct.pack('>H', 7))
        elif not peer.model:
            self._send(peer, 0xffff, MODEL_QUERY)
        elif peer.model in BUDS or peer.model == CASE:
            for prop, value in ((5, peer.active), (6, peer.staged)):
                if value is None:
                    self._send(peer, 3, struct.pack('>I', prop))

    def _reachability(self, kind, body):
        if len(body) != 2:
            return
        route, = struct.unpack('>H', body)
        if not 1 <= route <= 65534:
            return
        known = self.peers.get(route)
        if kind == 0x19:
            self._send(self.peers[0], 0x1a, struct.pack('>HH', 0, route))
            if known and self.image and known.model in BUDS:
                raise _LinkChanged('Earbud update route ended')
            self.peers.pop(route, None)
            return
        full = known is None and len(self.peers) >= 3
        self._send(self.peers[0], 0x18, struct.pack('>HH', 0x0b if full else 0, route))
        if not full and known is None:
            self.peers[route] = _Peer(route)
            self._read_missing(self.peers[route])

    def _identify(self, peer, kind, body):
        if kind == 0 and not body:
            if peer.protocol:
                raise _LinkChanged('AirPods updater session restarted')
            peer.synced = True
            self._read_missing(peer)
        elif kind == 2 and peer.synced and not peer.protocol and len(body) in (4, 6):
            status, version = struct.unpack_from('>HH', body)
            if status or not version:
                peer.phase = 'declined'
                return
            peer.protocol = version
            peer.supported = (version == 5 and len(body) == 4 or
                              version == 6 and body[4:] in (b'', b'\x00\x00'))
            self._read_missing(peer)
        elif kind == 0xffff and peer.protocol and not peer.model and body.startswith(MODEL_REPLY):
            raw = body[len(MODEL_REPLY):]
            if len(raw) != 5 or raw[:1] != b'A' or not raw[1:].isdigit():
                return
            peer.model = raw.decode('ascii')
            if peer.route == 0 and peer.model not in BUDS:
                raise RuntimeError('Primary endpoint is not a supported AirPods Pro 3 earbud')
            if any(other is not peer and other.model == peer.model for other in self.peers.values()):
                raise _LinkChanged('Ambiguous AirPods component identity')
            self._read_missing(peer)
        elif kind == 4 and len(body) == 26 and peer.model and peer.phase == 'discovering':
            status, prop, size, *version = struct.unpack('>H6I', body)
            if status == 0 and size == 16 and prop in (5, 6):
                if prop == 5:
                    peer.active = tuple(version)
                else:
                    peer.staged = tuple(version)
                if peer.active is not None and peer.staged is not None:
                    peer.phase = 'discovered'

    def _apply(self, peer):
        if peer.model in self.attempted:
            peer.phase = 'awaiting-readback'
            return
        # Record intent before writing: an exception cannot prove the buds missed Apply.
        if self.before_apply:
            self.before_apply(peer.model)
        self.attempted.add(peer.model)
        peer.phase = 'applying'
        self._send(peer, 0x0a)

    def _transfer(self, peer, kind, body):
        if kind == 6 and len(body) == 8 and peer.phase in SERVING:
            handle, offset, requested = struct.unpack('>HIH', body)
            status, data = 0, b''
            if handle != peer.asset_id:
                status = 0x11
            elif offset >= self.image.size:
                status = 4
            elif not requested:
                status = 5
            else:
                # The 12-byte range reply, AACP, and inner/outer UARP headers
                # must fit the peer's negotiated L2CAP MTU as a single SDU.
                headers = 34 if peer.route else 26
                maximum = min(971, getattr(self.transport, 'tx_max', 1005) - headers)
                if maximum < 1:
                    raise RuntimeError('Negotiated dongle MTU cannot carry firmware data')
                data = self.image.read(offset, min(requested, self.image.size - offset, maximum))
            self._send(peer, 7, struct.pack('>H', status) + body + struct.pack('>H', len(data)) + data)
            if data:
                peer.served = True
                peer.phase = 'transferring'
                self._last_progress = time.monotonic()
        elif kind == 8 and body in (b'\x00\x01', b'\x00\x02'):
            self._send(peer, 0x0e, body)
        elif kind == 9 and len(body) == 4 and peer.asset_id and struct.unpack_from('>H', body)[0] == peer.asset_id:
            self._send(peer, 0x0f, body)
            if peer.phase in SERVING:
                if body[2:] != b'\x00\x01':
                    peer.phase = 'declined'
                elif peer.served:
                    self._apply(peer)
        elif kind == 0x0b and len(body) == 4 and peer.phase == 'applying':
            status, disposition = struct.unpack('>HH', body)
            if status == 0 and disposition == 1:
                peer.phase = 'accepted'
            elif status == 0 and disposition in (3, 6):
                peer.phase = 'deferred'
            else:
                peer.phase = 'declined'

    def _feed(self, packet):
        if not 14 <= len(packet) <= 4096 or packet[:6] != HEADER or int.from_bytes(packet[6:8], 'little') != len(packet) - 8:
            return
        message = _unpack_message(packet[8:])
        if message is None:
            return
        kind, body = message
        root = self.peers[0]
        if kind in (0x17, 0x19):
            self._reachability(kind, body)
            return
        peer = root
        if kind == 0x1b:
            if len(body) < 8:
                return
            route, = struct.unpack_from('>H', body)
            message = _unpack_message(body[2:])
            if message is None:
                return
            peer = self.peers.get(route)
            if root.protocol < 5:
                self._send(root, 0x1c, struct.pack('>HH', 0 if peer and route else 0x0c, route))
            if peer is None or not route:
                return
            kind, body = message
        if kind in (0, 2, 4, 0xffff):
            self._identify(peer, kind, body)
        elif self.image and peer.model in BUDS and peer.supported:
            self._transfer(peer, kind, body)

    def _results(self):
        return {p.model: Component(p.model, p.route, p.protocol, _build(p.active), _build(p.staged), p.phase)
                for p in self.peers.values() if p.model in BUDS or p.model == CASE}

    def _discover(self, timeout):
        if not math.isfinite(timeout) or timeout <= 0:
            raise ValueError('Discovery timeout must be positive and finite')
        if self.started:
            raise RuntimeError('Open a fresh dongle update session for this operation')
        self.started = True
        self._read_missing(self.peers[0])
        deadline = time.monotonic() + timeout
        retry_at = time.monotonic() + 2
        retries = 0
        while (remaining := deadline - time.monotonic()) > 0:
            if {p.model for p in self.peers.values() if p.phase == 'discovered'} >= BUDS:
                break
            if retries < 2 and time.monotonic() >= retry_at:
                for peer in self.peers.values():
                    if peer.phase == 'discovering':
                        self._read_missing(peer)
                retries += 1
                retry_at = time.monotonic() + 2
            wait = min(remaining, max(.01, retry_at - time.monotonic())) if retries < 2 else remaining
            packet = self._receive(wait)
            if packet is not None:
                self._feed(packet)
        return self._results()

    def discover(self, timeout=15):
        return self._discover(timeout)

    def verify(self, catalog_build, timeout=15):
        release_order(catalog_build)
        self._discover(timeout)
        for peer in self.peers.values():
            if peer.model in BUDS:
                peer.phase = 'verified' if _build(peer.active) == catalog_build else 'not-active'
        return self._results()

    def install(self, verified_stream, catalog_build, *, before_apply=None, attempted_models=(),
                discovery_timeout=15, timeout_s=3600, idle_timeout=120):
        if not all(math.isfinite(t) and t > 0 for t in (timeout_s, idle_timeout)):
            raise ValueError('Update timeouts must be positive and finite')
        deadline = time.monotonic() + timeout_s
        image = _Image(verified_stream, catalog_build)
        self._discover(min(discovery_timeout, deadline - time.monotonic()))
        buds = [p for p in self.peers.values() if p.model in BUDS]
        if ({p.model for p in buds} != BUDS or any(not p.supported or p.phase != 'discovered' or
                _build(p.active) is None for p in buds)):
            raise RuntimeError('Need both identified Pro 3 earbuds with supported protocol and fresh versions')
        self.image = image
        self.before_apply = before_apply
        self.attempted = set(attempted_models)
        first_id = secrets.randbelow(65534) + 1
        try:
            for index, peer in enumerate(buds):
                if time.monotonic() >= deadline:
                    raise TimeoutError('AirPods update time limit reached')
                if peer.active == image.version:
                    peer.phase = 'up-to-date'
                elif peer.model in self.attempted:
                    peer.phase = 'awaiting-readback'
                elif peer.active > image.version:
                    peer.phase = 'declined'
                elif peer.staged == image.version:
                    self._apply(peer)
                elif peer.staged != EMPTY:
                    peer.phase = 'deferred'
                else:
                    peer.asset_id = (first_id - 1 + index) % 65534 + 1
                    peer.phase = 'offered'
                    self._send(peer, 5, image.offer(peer.asset_id))
            self._last_progress = time.monotonic()
            while any(p.phase not in TERMINAL for p in buds):
                remaining = min(deadline, self._last_progress + idle_timeout) - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError('Timed out waiting for AirPods firmware update progress')
                packet = self._receive(remaining)
                if packet is not None:
                    self._feed(packet)
        except (TimeoutError, _LinkChanged):
            if not self.attempted:
                raise
            for peer in buds:
                if peer.phase == 'applying':
                    peer.phase = 'awaiting-readback'
                elif peer.phase not in TERMINAL:
                    peer.phase = 'interrupted'
        return self._results()
