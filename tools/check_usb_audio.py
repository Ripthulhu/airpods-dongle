#!/usr/bin/env python3
"""Validate USB audio formats in the actual linked ARM firmware descriptor."""
import argparse
import json
import pathlib
import struct


def elf_symbol(data, name):
    if data[:7] != b'\x7fELF\x01\x01\x01':
        raise ValueError('Expected ELF32 little-endian firmware')
    offset = struct.unpack_from('<I', data, 32)[0]
    entry_size, count = struct.unpack_from('<HH', data, 46)
    if entry_size != 40 or offset + count*40 > len(data):
        raise ValueError('Invalid ELF section table')
    sections = [struct.unpack_from('<10I', data, offset + i*40) for i in range(count)]
    found = []
    # Compare in place. Copying the remaining string table for every symbol
    # can exhaust the descriptor check's time budget on a debug-symbol ELF.
    target_name = name.encode() + b'\0'
    for section in sections:
        if section[1] != 2:
            continue
        if section[9] != 16 or section[6] >= count:
            raise ValueError('Invalid ELF symbol table')
        strings = sections[section[6]]
        table = data[strings[4]:strings[4] + strings[5]]
        for at in range(section[4], section[4] + section[5], 16):
            label, address, size, _, _, index = struct.unpack_from('<IIIBBH', data, at)
            if not table.startswith(target_name, label):
                continue
            if index >= count:
                raise ValueError('Invalid descriptor section')
            target = sections[index]
            relative = address - target[3]
            if relative < 0 or relative + size > target[5]:
                raise ValueError('Descriptor exceeds its ELF section')
            start = target[4] + relative
            found.append(data[start:start + size])
    if len(found) != 1:
        raise ValueError('Expected one linked descriptor symbol')
    return found[0]


CONTROL_REPORT = bytes.fromhex(
    '05 0c 09 01 a1 01 85 01 15 00 26 ff 03 19 00 2a ff 03 95 01 75 10 81 00 c0 '
    '06 31 ff 09 01 a1 01 85 02 15 00 26 ff 00 75 08 95 3f 09 01 b1 02 85 03 09 02 b1 02 c0')
MOTION_REPORT = bytes.fromhex(
    '06 31 ff 09 03 a1 02 15 00 26 ff 00 75 08 85 04 '
    '95 32 09 01 81 02 85 05 95 01 09 02 b1 02 c0')
AUDIO_REPORT = CONTROL_REPORT[:-1] + MOTION_REPORT + CONTROL_REPORT[-1:]


def audio_hid_interface(motion_enabled):
    length = len(AUDIO_REPORT if motion_enabled else CONTROL_REPORT)
    return bytes((
        9, 4, 5, 0, 1, 3, 0, 0, 7,
        9, 0x21, 0x11, 1, 0, 1, 0x22, length, 0,
        7, 5, 0x85, 3, 64 if motion_enabled else 16, 0, 5,
    ))


def validate(data, float_enabled=True, motion_enabled=False, explicit_feedback=False):
    if len(data) < 9 or data[:2] != b'\x09\x02' or struct.unpack_from('<H', data, 2)[0] != len(data):
        raise ValueError('Incorrect configuration descriptor length')
    formats, interfaces, hid_interfaces = {}, set(), []
    current = None
    offset = 0
    while offset < len(data):
        size, kind = data[offset:offset + 2]
        if size < 2 or offset + size > len(data):
            raise ValueError('Invalid USB descriptor boundary')
        item = data[offset:offset + size]
        if kind == 4:
            if size != 9:
                raise ValueError('Invalid interface descriptor')
            current = (item[2], item[3])
            interfaces.add(item[2])
            if item[5] == 3:
                hid_interfaces.append(current)
            if current[0] in (1, 2):
                feedback = explicit_feedback and current[0] == 1
                if item[4] != (1 + int(feedback) if current[1] else 0):
                    raise ValueError('Incorrect endpoint count for audio alternate setting')
                if current[1]:
                    if current in formats:
                        raise ValueError('Duplicate audio alternate setting')
                    formats[current] = {}
        elif kind == 5 and size != 7:
            raise ValueError('Invalid endpoint descriptor')
        elif kind == 5 and current in ((1, 0), (2, 0)):
            raise ValueError('Endpoint present on idle audio alternate')
        elif kind == 5 and item[2] == 0x86 and current not in formats:
            raise ValueError('Feedback endpoint assigned to another interface')
        elif current in formats:
            value = formats[current]
            if kind == 0x24 and item[2] == 1:
                value['format'] = struct.unpack_from('<I', item, 6)[0]
                value['channels'] = item[10]
            elif kind == 0x24 and item[2] == 2:
                value['subslot'], value['bits'] = item[4:6]
            elif kind == 5:
                if 'endpoint' in value:
                    if (not explicit_feedback or current[0] != 1 or 'feedback' in value or
                            item != bytes((7, 5, 0x86, 0x11, 4, 0, 1))):
                        raise ValueError('Unexpected or invalid audio feedback endpoint')
                    value['feedback'] = dict(endpoint=item[2], packet_bytes=item[4], interval=item[6])
                else:
                    async_data = current[0] == 2 or explicit_feedback
                    if item[3] != (0x05 if async_data else 0x09):
                        raise ValueError('Incorrect audio data synchronization type')
                    value['endpoint'] = item[2]
                    value['packet_bytes'] = struct.unpack_from('<H', item, 4)[0]
                    value['interval'] = item[6]
        offset += size
    expected = {
        (1, 1): dict(format=1, channels=2, subslot=2, bits=16, endpoint=1, packet_bytes=196, interval=1),
        (2, 1): dict(format=1, channels=1, subslot=2, bits=16, endpoint=0x81, packet_bytes=130, interval=1),
    }
    if float_enabled:
        expected[(1, 2)] = dict(format=4, channels=2, subslot=4, bits=32, endpoint=1, packet_bytes=392, interval=1)
        expected[(1, 3)] = dict(format=1, channels=2, subslot=4, bits=32, endpoint=1, packet_bytes=392, interval=1)
    if explicit_feedback:
        for (itf, _), value in expected.items():
            if itf == 1:
                value['feedback'] = dict(endpoint=0x86, packet_bytes=4, interval=1)
    count = 6
    if formats != expected or interfaces != set(range(count)) or data[4] != count:
        raise ValueError('Linked USB interfaces or audio alternatives do not match their contract: %r' % formats)
    if hid_interfaces != [(5, 0)] or not data.endswith(audio_hid_interface(motion_enabled)):
        raise ValueError('Expected one HID interface with the matching report span and endpoint')
    return {f'{itf}:{alt}': value for (itf, alt), value in formats.items()}


def validate_control(data):
    if len(data) < 9 or data[:2] != b'\x09\x02' or struct.unpack_from('<H', data, 2)[0] != len(data) or data[4:6] != b'\x03\x01':
        raise ValueError('Incorrect control-only configuration header')
    interfaces, endpoints, associations, unions, call_interfaces = {}, {}, [], [], []
    current, hid_reports, offset = None, 0, 9
    while offset < len(data):
        if len(data) - offset < 2:
            raise ValueError('Truncated control-only descriptor')
        size, kind = data[offset:offset + 2]
        if size < 2 or offset + size > len(data):
            raise ValueError('Invalid control-only descriptor boundary')
        item = data[offset:offset + size]
        if kind == 4:
            if size != 9 or item[3] != 0 or item[2] in interfaces:
                raise ValueError('Invalid control-only interface')
            current = item[2]
            interfaces[current] = tuple(item[4:8])
            endpoints[current] = []
        elif kind == 5:
            if size != 7 or current not in endpoints:
                raise ValueError('Invalid control-only endpoint')
            endpoints[current].append((item[2], item[3], struct.unpack_from('<H', item, 4)[0], item[6]))
        elif kind == 11:
            if size != 8:
                raise ValueError('Invalid control-only association')
            associations.append(tuple(item[2:7]))
        elif kind == 0x24:
            if current != 0 or size < 3:
                raise ValueError('Unexpected control-only class descriptor')
            if item[2] == 6:
                unions.append(tuple(item[3:]))
            elif item[2] == 1:
                if size != 5:
                    raise ValueError('Invalid CDC call management descriptor')
                call_interfaces.append(item[4])
            elif item[2] not in (0, 2):
                raise ValueError('Unexpected CDC functional descriptor')
        elif kind == 0x21:
            if current != 2 or size != 9 or item[5:7] != b'\x01\x22' or struct.unpack_from('<H', item, 7)[0] != len(CONTROL_REPORT):
                raise ValueError('Invalid control-only HID report descriptor')
            hid_reports += 1
        else:
            raise ValueError('Unexpected control-only descriptor')
        offset += size
    if (interfaces != {0: (1, 2, 2, 0), 1: (2, 10, 0, 0), 2: (1, 3, 0, 0)} or
        endpoints != {0: [(0x83, 3, 8, 16)], 1: [(4, 2, 64, 0), (0x84, 2, 64, 0)], 2: [(0x85, 3, 16, 5)]} or
        associations != [(0, 2, 2, 2, 0)] or unions != [(0, 1)] or call_interfaces != [1] or hid_reports != 1):
        raise ValueError('Control-only CDC/HID interface contract mismatch')


def validate_firmware(data, float_enabled=True, explicit_feedback=False):
    devices = [elf_symbol(data, name) for name in ('desc_device', 'desc_device_control')]
    for descriptor, pid in zip(devices, (0x4015, 0x4005)):
        if (len(descriptor) != 18 or descriptor[:2] != b'\x12\x01' or
            struct.unpack_from('<HH', descriptor, 8) != (0xcafe, pid) or
            descriptor[14:18] != b'\x01\x02\x03\x01'):
            raise ValueError('Incorrect USB device identity')
    revision, control_revision = (struct.unpack_from('<H', device, 12)[0] for device in devices)
    if control_revision != 0x0100 or revision not in (0x0100, 0x0102):
        raise ValueError('Incorrect USB device revision')
    if devices[0][:10] + devices[0][14:] != devices[1][:10] + devices[1][14:]:
        raise ValueError('USB personalities must preserve device fields other than product ID and revision')
    if elf_symbol(data, 'desc_hid_report') != CONTROL_REPORT:
        raise ValueError('USB control reports changed')
    motion_enabled = revision == 0x0102
    if motion_enabled and elf_symbol(data, 'desc_hid_audio') != AUDIO_REPORT:
        raise ValueError('Incorrect USB motion report descriptor')
    validate_control(elf_symbol(data, 'desc_configuration_control'))
    return validate(elf_symbol(data, 'desc_configuration'), float_enabled, motion_enabled, explicit_feedback)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('firmware', type=pathlib.Path)
    parser.add_argument('--s16-only', action='store_true')
    parser.add_argument('--explicit-feedback', action='store_true')
    args = parser.parse_args()
    print(json.dumps(validate_firmware(args.firmware.read_bytes(), not args.s16_only, args.explicit_feedback), indent=2))


if __name__ == '__main__':
    main()
