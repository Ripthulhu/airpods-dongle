"""Collect a single optional primary-earbud MTIC asset over the idle USB route."""
from contextlib import suppress
import os
import struct
import time

from airpods_export import save_new
from audio_diagnostics import typed_request
from dongle_protocol import FEATURES, LAYOUTS


STATUS = LAYOUTS['mtic_status']
LIMITS = STATUS['constants']
OPS = STATUS['groups']['operation']


def _offer(status):
    if len(status) != STATUS['size'] or status[0] != STATUS['version'] or status[3]:
        raise RuntimeError('Malformed MTIC status')
    if status[1] == 0:
        return None
    if status[1] != 1 or status[2] not in (5, 6) or status[4:9] not in (b'A3063', b'A3064'):
        raise RuntimeError('Unexpected MTIC source')
    tag, kind, asset_id, *version, size, parts = struct.unpack_from('>4sHH5IH', status, 25)
    if (tag != b'MTIC' or kind != 10 or not 1 <= asset_id <= 65534 or
            not 1 <= parts <= LIMITS['max_parts'] or not 44+40*parts <= size <= LIMITS['max_bytes']):
        raise RuntimeError('Invalid MTIC announcement')
    return tuple(version), size, parts


def validate_asset(raw, version, size, parts):
    """Validate all sections, preserving opaque descriptors and raw event bytes."""
    if (len(raw) != size or not 44 <= size <= LIMITS['max_bytes'] or
            not 1 <= parts <= LIMITS['max_parts'] or 44+40*parts > size):
        raise RuntimeError('Truncated MTIC asset')
    fields = struct.unpack_from('>11I', raw)
    if fields[:7] != (2, 44, size, *version) or fields[9:] != (44, parts*40):
        raise RuntimeError('MTIC header differs from the announcement')
    spans = []
    sections = []

    def section(start, length):
        end = start+length
        if end > size or (length and start < 44+40*parts):
            raise RuntimeError('MTIC section is out of bounds')
        if length:
            spans.append((start, end))

    section(*fields[7:9])
    for index in range(parts):
        row = struct.unpack_from('>I4s8I', raw, 44+40*index)
        if row[0] != 40 or row[1] != b'MTIC':
            raise RuntimeError('Invalid MTIC descriptor')
        if not row[7] or not row[9]:
            raise RuntimeError('Missing MTIC metadata or payload')
        section(*row[6:8])
        section(*row[8:10])
        sections.append(row[6:10])
    spans.sort()
    if any(a[1] > b[0] for a, b in zip(spans, spans[1:])):
        raise RuntimeError('Overlapping MTIC sections')


    return sections


# LibrePods MticReceiverReport and MticBatteryHealth, Pro 3 9B47 only.
# TMAP offsets are in the little-endian payload. The surrounding UARP is big-endian.
BUILD = (9, 1, 47, 0)
SCHEMAS = {
    # Event: exact row length, kind, (name, struct format, offset).
    0x10000: (595, 'dsp', (
        ('worn', 'B', 0x51), ('host_code', 'I', 0x71), ('anc_code', 'I', 0x90),
        ('noise_raw', 'h', 0x94), ('attenuation_raw', 'h', 0xac), ('adaptations', 'H', 0xdc),
        ('freezes', 'H', 0xde), ('wind_raw', 'h', 0xe0))),
    0x100000: (114, 'personalized_volume', (
        ('manual', 'H', 0x52), ('automatic', 'H', 0x5a), ('more', 'H', 0x5e),
        ('less', 'H', 0x60), ('undo', 'H', 0x62))),
    0x110001: (451, 'audio', (
        ('stream', 'B', 0x51), ('codec', 'B', 0x52), ('duration_raw', 'H', 0x53),
        ('raw_55', '5H', 0x55), ('raw_5f', '5H', 0x5f), ('raw_69', '5H', 0x69), ('raw_73', '5H', 0x73),
        # Keep the legacy keys. On 9B47 dwn0 these counters tally audio blocks
        # at the low and high thresholds. Firmware can round down or reset either count.
        ('silent_packets', 'I', 0x7d), ('loud_packets', 'I', 0x81),
        # 9B47 AccessoryAudioQualityV2Metric. Keep reported and hardware levels
        # separate and leave the G/B counters raw (no inferred loss rate).
        ('volume_mode_start', 'B', 0x85), ('volume_level_start', 'B', 0x86),
        ('volume_hw_level_start', 'B', 0x87), ('volume_mode_end', 'B', 0x88),
        ('volume_level_end', 'B', 0x89), ('volume_hw_level_end', 'B', 0x8a),
        ('volume_mode_changes', 'H', 0x8b), ('volume_level_changes', 'H', 0x8d),
        ('volume_hw_level_changes', 'H', 0x8f),
        ('esco_gcount', 'I', 0xa1), ('esco_bcount', 'I', 0xa5),
        ('a2dp_gcount', 'I', 0xa9), ('a2dp_bcount', 'I', 0xad),
        ('swap_requests', 'B', 0x1b1), ('swap_requests_bad_pri_snr', 'B', 0x1b2),
        ('swap_requests_bad_pri_afh', 'B', 0x1b3), ('swap_requests_bad_pri_retx', 'B', 0x1b4),
        ('swap_requests_cooldown_expiry', 'B', 0x1b5), ('swap_blocked_cooldown_bins', '7B', 0x1b6),
        ('swaps_completed', 'B', 0x1bd), ('swaps_with_regression', 'B', 0x1be),
        ('swap_peak_snr_improvement', 'b', 0x1bf), ('swap_avg_snr_improvement', 'b', 0x1c0),
        ('swap_peak_rssi_improvement', 'b', 0x1c1), ('swap_avg_rssi_improvement', 'b', 0x1c2))),
    0x140000: (141, 'dynamic_charge', (
        ('requests', 'I', 0x51), ('sessions', 'I', 0x82), ('sessions_without_utc', 'I', 0x86))),
    0x170000: (111, 'connection', (
        ('event', 'B', 0x51), ('status', 'H', 0x52), ('timeouts', 'B', 0x5a),
        ('since_swap_raw', 'I', 0x5f), ('connections_since_boot', 'H', 0x63),
        ('state', 'B', 0x65), ('trigger', 'B', 0x66), ('devices', 'B', 0x69), ('audio_state', 'B', 0x6d))),
    0x180000: (107, 'conversation', (
        ('seconds', 'H', 0x51), ('end_reason', 'B', 0x53), ('false_transitions', 'B', 0x54),
        ('quiesce_ms', 'H', 0x59), ('mode_change_ms', 'H', 0x5b))),
    0x190000: (155, 'conversation_daily', (
        ('triggers', 'H', 0x51), ('false_starts', 'H', 0x53), ('false_transitions', 'H', 0x55),
        ('pauses', 'H', 0x5b), ('call_pauses', 'H', 0x61), ('source_pauses', 'H', 0x63),
        ('pause_seconds', 'I', 0x65), ('session_seconds', 'I', 0x6d))),
    0x220000: (132, 'stem', (
        ('event', 'H', 0x52), ('action', 'H', 0x54), ('error', 'H', 0x5a),
        ('duration_raw', 'H', 0x5c), ('peak_raw', 'i', 0x70))),
    0x230000: (141, 'swipe', (
        ('event', 'H', 0x52), ('action', 'H', 0x54), ('error', 'H', 0x5a),
        ('prediction_raw', 'H', 0x5c), ('start_raw', 'h', 0x5e), ('end_raw', 'h', 0x60),
        ('peak_raw', 'h', 0x68), ('consecutive', 'I', 0x75))),
}


def _event(meta):
    if len(meta) != 25:
        return None
    model_tag, event_tag = 0x20158200, 0x20158201
    fields = {}
    pos = 0
    for _ in range(2):
        tag, size = struct.unpack_from('>II', meta, pos)
        if tag in fields or size != {model_tag: 5, event_tag: 4}.get(tag):
            return None
        fields[tag] = meta[pos+8:pos+8+size]
        pos += 8 + size
    if fields[model_tag] != b'A3064':
        return None
    return int.from_bytes(fields[event_tag], 'big')


def _battery(event, data):
    if event in (0x80000, 0x80001) and len(data) == 213:
        capacity, = struct.unpack_from('<H', data, 0x8d)
        if 0 < capacity < 0xffff:
            return dict(kind='battery_capacity', capacity_mah=capacity / 10)
    if event == 0x90000 and len(data) == 1015:
        cycles, high, average, low = struct.unpack_from('<Hhhh', data, 0x85)
        capacity, = struct.unpack_from('<H', data, 0x91)
        seconds, = struct.unpack_from('<I', data, 0x71)
        return dict(kind='battery_health', cycles=cycles if cycles != 0xffff else None,
                    capacity_mah=capacity if 0 < capacity < 0xffff else None,
                    charging_seconds=seconds if seconds != 0xffffffff else None,
                    temperature_c=dict(minimum=low, average=average, maximum=high)
                    if -32768 < low <= average <= high < 32767 else None)


def _report(meta, data):
    event = _event(meta)
    if event is None or len(data) <= 0x35 or data[0x35] not in (1, 2):
        return None
    side = data[0x35]
    battery = _battery(event, data)
    if battery is not None:
        return dict(side=side, **battery)
    schema = SCHEMAS.get(event)
    if not schema or len(data) != schema[0] or data[0x50] not in (1, 2):
        return None
    if struct.unpack_from('<I', data, 0x40)[0] != 0x9102f0 or struct.unpack_from('<I', data, 0x4c)[0] != event:
        return None
    report = dict(kind=schema[1], side=side, role=data[0x50])
    for key, fmt, offset in schema[2]:
        values = struct.unpack_from('<'+fmt, data, offset)
        report[key] = values[0] if len(values) == 1 else values
    return report


def collect(device, generation, peer, path=None, *, finish=False):
    if not generation or len(peer) != 6 or peer in (bytes(6), b'\xff'*6):
        raise RuntimeError('Connect both earbuds and wait for the settings connection')
    if finish and path is None:
        raise RuntimeError('Completion requires a saved diagnostic file')
    if path is not None and os.path.lexists(path):
        raise RuntimeError('Choose a new file to save the MTIC report')
    feature = FEATURES['mtic_read']
    start = time.monotonic()
    opened = typed_request(device, bytes((feature, OPS['open'], 1)) + peer + struct.pack('<I', generation), generation)
    if len(opened) != 5 or opened[0] != 1 or not any(opened[1:]):
        raise RuntimeError('Invalid MTIC session')

    def command(op, body=b''):
        return typed_request(device, bytes((feature, OPS[op])) + opened[1:] + body, generation)

    try:
        while True:
            status = command('poll')
            offer = _offer(status)
            if offer:
                break
            if time.monotonic()-start >= 15:
                raise RuntimeError('No MTIC report offered by the primary earbud within 15 seconds')
            time.sleep(.08)
        version, size, parts = offer
        raw = bytearray()
        last_progress = time.monotonic()
        while len(raw) < size:
            if time.monotonic()-last_progress > 5 or time.monotonic()-start > 110:
                raise RuntimeError('Timed out waiting for MTIC data')
            offset = struct.pack('<I', len(raw))
            chunk = command('read', offset)
            if not chunk:
                time.sleep(.025)
                continue
            if chunk[:4] != offset or not 1 <= len(chunk)-4 <= min(LIMITS['max_chunk'], size-len(raw)):
                raise RuntimeError('Invalid MTIC range')
            raw.extend(chunk[4:])
            last_progress = time.monotonic()
        sections = validate_asset(raw, version, size, parts)
        active = struct.unpack_from('>4I', status, 9)
        reports = []
        if active == version == BUILD:
            for index, (mo, ml, po, pl) in enumerate(sections):
                report = _report(raw[mo:mo+ml], raw[po:po+pl])
                if report is not None:
                    reports.append(dict(row=index, **report))
        result = dict(source=status[4:9].decode('ascii'), active_version=active, asset_version=version,
                      descriptors=parts, bytes=size, reports=reports, unknown_rows=parts - len(reports))
        if path is None:
            return {**result, 'completion': 'not_requested'}
        # A success reply may consume the pending report. Save a complete
        # copy first and never acknowledge a failed validation or file write.
        save_new(path, raw)
        if not finish:
            return {**result, 'completion': 'not_requested'}
        if command('finish'):
            raise RuntimeError('MTIC saved, but the completion request was not confirmed')
        deadline = time.monotonic()+3
        while time.monotonic() < deadline:
            reply = command('poll')
            if len(reply) != len(status) or reply[0] != status[0] or reply[2:] != status[2:]:
                raise RuntimeError('MTIC saved, but the source changed before confirmation')
            if reply[1] == 2:
                return {**result, 'completion': 'confirmed'}
            time.sleep(.08)
        raise RuntimeError('MTIC saved, but the earbud did not confirm completion')
    finally:
        with suppress(OSError, RuntimeError):
            command('close')
