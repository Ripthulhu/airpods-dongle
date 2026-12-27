import importlib.util
import pathlib
import struct
import unittest
from unittest.mock import patch

path = pathlib.Path(__file__).resolve().parents[1] / 'tools/check_usb_audio.py'
spec = importlib.util.spec_from_file_location('check_usb_audio', path)
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)


def configuration(floating=True, motion=False, explicit_feedback=False):
    result = bytearray((9, 2, 0, 0, 6, 1, 0, 0x80, 50))
    for itf in range(5):
        result.extend((9, 4, itf, 0, 0, 1, 0, 0x20, 0))
        if itf not in (1, 2):
            continue
        for alt in range(1, (4 if floating and itf == 1 else 2)):
            kind = 4 if alt == 2 else 1
            channels = 2 if itf == 1 else 1
            slot = 4 if alt >= 2 else 2
            packet = 392 if alt >= 2 else 196 if itf == 1 else 130
            feedback = explicit_feedback and itf == 1
            result.extend((9, 4, itf, alt, 1 + int(feedback), 1, 2, 0x20, 0))
            general = bytearray((16, 0x24, 1, 1, 0, 1))
            general.extend(struct.pack('<I', kind))
            general.extend((channels, 0, 0, 0, 0, 0))
            result.extend(general)
            result.extend((6, 0x24, 2, 1, slot, slot*8))
            attributes = 0x05 if feedback or itf == 2 else 0x09
            result.extend((7, 5, 1 if itf == 1 else 0x81, attributes, packet & 255, packet >> 8, 1))
            if feedback:
                result.extend((7, 5, 0x86, 0x11, 4, 0, 1))
    result.extend(check.audio_hid_interface(motion))
    struct.pack_into('<H', result, 2, len(result))
    return result


def control_configuration():
    result = bytearray((9, 2, 0, 0, 3, 1, 0, 0x80, 50))
    result.extend((8, 11, 0, 2, 2, 2, 0, 6))
    result.extend((9, 4, 0, 0, 1, 2, 2, 0, 6))
    result.extend((5, 0x24, 0, 0x20, 1, 5, 0x24, 1, 0, 1))
    result.extend((4, 0x24, 2, 2, 5, 0x24, 6, 0, 1))
    result.extend((7, 5, 0x83, 3, 8, 0, 16))
    result.extend((9, 4, 1, 0, 2, 10, 0, 0, 0))
    result.extend((7, 5, 4, 2, 64, 0, 0, 7, 5, 0x84, 2, 64, 0, 0))
    result.extend((9, 4, 2, 0, 1, 3, 0, 0, 7))
    result.extend((9, 0x21, 0x11, 1, 0, 1, 0x22, len(check.CONTROL_REPORT), 0))
    result.extend((7, 5, 0x85, 3, 16, 0, 5))
    struct.pack_into('<H', result, 2, len(result))
    return result


class UsbAudioDescriptorTests(unittest.TestCase):
    def test_control_only_has_no_audio_and_contiguous_interfaces(self):
        check.validate_control(control_configuration())
        for needle, offset, replacement in (
            (bytes((9, 4, 2, 0, 1, 3)), 2, 5),  # Sparse old HID interface number.
            (bytes((9, 4, 2, 0, 1, 3)), 5, 1),  # Accidental audio interface.
            (bytes((7, 5, 0x85, 3)), 2, 0x83),  # Colliding CDC/HID endpoints.
            (bytes((5, 0x24, 6, 0, 1)), 4, 4),  # Old CDC union references.
        ):
            data = control_configuration()
            data[data.index(needle) + offset] = replacement
            with self.assertRaises(ValueError):
                check.validate_control(data)
        with self.assertRaises(ValueError):
            check.validate_control(control_configuration()[:-1])

    def test_linked_check_requires_both_personalities(self):
        device = bytearray(struct.pack('<BBHBBBBHHHBBBB', 18, 1, 0x200, 0xef, 2, 1, 64,
                                       0xcafe, 0x4015, 0x100, 1, 2, 3, 1))
        control = bytearray(device)
        struct.pack_into('<H', control, 10, 0x4005)
        symbols = dict(desc_device=device, desc_device_control=control,
                       desc_configuration=configuration(), desc_configuration_control=control_configuration(),
                       desc_hid_report=check.CONTROL_REPORT)
        with patch.object(check, 'elf_symbol', side_effect=lambda _, name: symbols[name]):
            self.assertIn('1:2', check.validate_firmware(b'ELF'))
            symbols['desc_configuration'] = configuration(False)
            self.assertNotIn('1:2', check.validate_firmware(b'ELF', False))
            control[16] = 0  # Dropping the serial would lose selected-device identity.
            with self.assertRaises(ValueError):
                check.validate_firmware(b'ELF', False)
            control[16] = 3
            struct.pack_into('<H', control, 10, 0x4015)
            with self.assertRaises(ValueError):
                check.validate_firmware(b'ELF', False)

    def test_formats_and_compatibility_build(self):
        formats = check.validate(configuration())
        self.assertEqual(formats['1:2']['format'], 4)
        self.assertEqual(formats['1:2']['packet_bytes'], 392)
        self.assertEqual(formats['1:3'], dict(format=1, channels=2, subslot=4, bits=32,
                                           endpoint=1, packet_bytes=392, interval=1))
        self.assertEqual(formats['2:1']['bits'], 16)
        self.assertNotIn('1:2', check.validate(configuration(False), False))
        self.assertNotIn('1:3', check.validate(configuration(False), False))

    def test_motion_uses_existing_hid_interface_and_endpoint(self):
        data = configuration(motion=True)
        self.assertIn('1:3', check.validate(data, motion_enabled=True))
        with self.assertRaises(ValueError):
            check.validate(data)
        data[-5] = 0x86
        with self.assertRaises(ValueError):
            check.validate(data, motion_enabled=True)

    def test_explicit_feedback_for_every_speaker_alternate(self):
        for floating in (False, True):
            data = configuration(floating, explicit_feedback=True)
            formats = check.validate(data, floating, explicit_feedback=True)
            for key, value in formats.items():
                if key.startswith('1:'):
                    self.assertEqual(value['feedback'], dict(endpoint=0x86, packet_bytes=4, interval=1))
            self.assertEqual(formats['2:1'], check.validate(configuration())['2:1'])
            with self.assertRaises(ValueError):
                check.validate(data, floating)
            with self.assertRaises(ValueError):
                check.validate(configuration(floating), floating, explicit_feedback=True)

    def test_explicit_feedback_rejects_malformed_endpoints(self):
        feedback = bytes((7, 5, 0x86, 0x11, 4, 0, 1))
        data = configuration(explicit_feedback=True)
        for alt in (1, 2, 3):
            start = data.index(bytes((9, 4, 1, alt)))
            endpoint = data.index(feedback, start)
            for at, wrong in ((start+4, 1), (endpoint-4, 0x09), (endpoint+2, 0x85),
                              (endpoint+3, 0x05), (endpoint+4, 3), (endpoint+6, 4)):
                broken = bytearray(data)
                broken[at] = wrong
                with self.subTest(alt=alt, at=at), self.assertRaises(ValueError):
                    check.validate(broken, explicit_feedback=True)
            for replacement in (b'', feedback * 2):
                broken = data[:endpoint] + replacement + data[endpoint+len(feedback):]
                struct.pack_into('<H', broken, 2, len(broken))
                with self.subTest(alt=alt, count=len(replacement)), self.assertRaises(ValueError):
                    check.validate(broken, explicit_feedback=True)

    def test_linked_check_rejects_reuse_of_legacy_report_ids(self):
        device = bytes.fromhex('12 01 00 02 ef 02 01 40 fe ca 15 40 02 01 01 02 03 01')
        control = bytes.fromhex('12 01 00 02 ef 02 01 40 fe ca 05 40 00 01 01 02 03 01')
        audio_reports = check.AUDIO_REPORT
        symbols = dict(desc_device=device, desc_device_control=control,
                       desc_configuration=configuration(motion=True),
                       desc_configuration_control=control_configuration(),
                       desc_hid_report=check.CONTROL_REPORT, desc_hid_audio=audio_reports)
        with patch.object(check, 'elf_symbol', side_effect=lambda _, name: symbols[name]):
            self.assertIn('1:3', check.validate_firmware(b'ELF'))
            for new, old in ((4, 1), (5, 2)):
                symbols['desc_hid_audio'] = audio_reports.replace(bytes((0x85, new)), bytes((0x85, old)))
                with self.assertRaises(ValueError):
                    check.validate_firmware(b'ELF')
            symbols['desc_hid_audio'] = check.CONTROL_REPORT + check.MOTION_REPORT.replace(b'\xa1\x02', b'\xa1\x01')
            with self.assertRaises(ValueError):
                check.validate_firmware(b'ELF')

    def test_pcm32_requires_integer_format_and_complete_stereo_slots(self):
        for offset, replacement in ((6, 4), (20, 2), (21, 24)):
            data = configuration()
            at = data.index(bytes((9, 4, 1, 3))) + 9
            data[at + offset] = replacement
            with self.assertRaises(ValueError):
                check.validate(data)

    def test_wrong_contract_and_lengths(self):
        for data in (configuration()[:-1], configuration(False), bytes(9)):
            with self.assertRaises(ValueError):
                check.validate(data)
        data = configuration()
        at = data.index(bytes((6, 0x24, 2, 1, 4, 32)))
        data[at + 5] = 24
        with self.assertRaises(ValueError):
            check.validate(data)

    def test_exact_terminated_symbol_and_duplicate_detection(self):
        image = bytearray(256)
        image[:7] = b'\x7fELF\x01\x01\x01'
        struct.pack_into('<I', image, 32, 52)
        struct.pack_into('<HH', image, 46, 40, 3)
        struct.pack_into('<10I', image, 52, 0, 2, 0, 0, 172, 32, 1, 0, 0, 16)
        struct.pack_into('<10I', image, 92, 0, 3, 0, 0, 204, 12, 0, 0, 0, 0)
        struct.pack_into('<10I', image, 132, 0, 1, 0, 100, 216, 3, 0, 0, 0, 0)
        image[204:219] = b'descX\0desc\0\0abc'
        for at, label in ((172, 0), (188, 6)):
            struct.pack_into('<IIIBBH', image, at, label, 100, 3, 0, 0, 2)
        self.assertEqual(check.elf_symbol(image, 'desc'), b'abc')
        struct.pack_into('<I', image, 172, 6)
        with self.assertRaises(ValueError):
            check.elf_symbol(image, 'desc')
        struct.pack_into('<I', image, 92+20, 10)
        with self.assertRaises(ValueError):
            check.elf_symbol(image, 'desc')

    def test_refuses_non_arm_elf(self):
        with self.assertRaises(ValueError):
            check.elf_symbol(b'not a firmware image', 'desc_configuration')
