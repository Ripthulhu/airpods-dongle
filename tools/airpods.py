#!/usr/bin/env python3
"""Control AirPods through the dongle's existing USB HID interface (Python 3.10+)."""
import argparse
from contextlib import nullcontext
from datetime import datetime, timezone
import json
import secrets
import struct
import sys
import time

from audio_diagnostics import Hid, RequestRejected, SessionChanged, Unsupported, typed_request
from airpods_att import PRO3_MODELS, AttSettings, CaseFirmwareUnavailable, Unconfirmed as AttUnconfirmed
import airpods_catalog
from airpods_hearing import HearingSettings, PARAMETERS
import airpods_hearing
import airpods_stems
from airpods_battery import read_battery_state
# Setting IDs, value names and encodings are generated from protocol/dongle-protocol.json;
# model gating stays in firmware.
from dongle_protocol import EXTENDED_SETTINGS, HOLD_ACTIONS as HOLD, HOLD_MODE_BITS, HOLD_MODE_MINIMUM_SELECTED
from dongle_protocol import FEATURES, LAYOUTS, PERCENT_FLAGS, RPC_ERRORS, SETTINGS, TOGGLE


GAME_BUFFER = LAYOUTS['game_buffer']
GAME_BUFFER_MS = {str(ms): ms for ms in GAME_BUFFER['groups']['target'].values()}
EXTRA_SETTINGS = {'loud-sound-reduction': TOGGLE, 'game-mode': TOGGLE, 'game-buffer': GAME_BUFFER_MS}
SETTING_NAMES = tuple(SETTINGS) + tuple(EXTRA_SETTINGS) + tuple(PARAMETERS)


def value_help(name):
    if name in PARAMETERS:
        return airpods_hearing.value_help(name)
    kind = EXTRA_SETTINGS[name] if name in EXTRA_SETTINGS else SETTINGS[name][1]
    if isinstance(kind, dict):
        return ', '.join(kind)
    if kind == 'percent':
        return 'integer 0..100'
    if kind == 'modes':
        return 'at least two distinct modes, comma-separated: ' + ', '.join(HOLD_MODE_BITS)
    return 'left,right actions, comma-separated: noise-control or siri for each ear'


def encode(name, value):
    if name in PARAMETERS:
        return airpods_hearing.encode(name, value)
    if name in EXTRA_SETTINGS:
        if value not in EXTRA_SETTINGS[name]:
            raise ValueError(value_help(name))
        return GAME_BUFFER_MS[value] if name == 'game-buffer' else value == 'on'
    control, kind = SETTINGS[name]
    if isinstance(kind, dict):
        if value not in kind:
            raise ValueError(value_help(name))
        return kind[value]
    if kind == 'percent':
        if not value.isascii() or not value.isdecimal() or not 0 <= int(value) <= 100:
            raise ValueError(value_help(name))
        return int(value) | PERCENT_FLAGS.get(control, 0)
    parts = value.split(',')
    if kind == 'modes':
        if (len(parts) < HOLD_MODE_MINIMUM_SELECTED or len(set(parts)) != len(parts) or
                any(p not in HOLD_MODE_BITS for p in parts)):
            raise ValueError(value_help(name))
        return sum(HOLD_MODE_BITS[p] for p in parts)
    if len(parts) != 2 or any(p not in HOLD for p in parts):
        raise ValueError(value_help(name))
    left, right = parts
    # The device stores the right ear in the low byte and the left ear in the next byte.
    return HOLD[right] | HOLD[left] << 8


def decode(name, raw):
    control, kind = SETTINGS[name]
    if isinstance(kind, dict):
        for word, value in kind.items():
            if raw == value:
                return word
    elif kind == 'percent':
        value = raw & 0xff if control in PERCENT_FLAGS else raw
        if raw == (value | PERCENT_FLAGS.get(control, 0)) and value <= 100:
            return str(value)
    elif (kind == 'modes' and not raw & ~sum(HOLD_MODE_BITS.values()) and
          raw.bit_count() >= HOLD_MODE_MINIMUM_SELECTED):
        return ','.join(word for word, bit in HOLD_MODE_BITS.items() if raw & bit)
    elif kind == 'actions':
        actions = {v: k for k, v in HOLD.items()}
        if raw <= 0xffff and (raw & 255) in actions and (raw >> 8) in actions:
            right, left = actions[raw & 255], actions[raw >> 8]
            return left + ',' + right
    return f'unknown device value (0x{raw:x})'


def snapshot(data):
    if len(data) < 2 or data[0] != 1 or len(data) != 2 + 13 * data[1]:
        raise RuntimeError('Malformed settings snapshot')
    result = {}
    for offset in range(2, len(data), 13):
        control = data[offset]
        age, revision, value = struct.unpack_from('<III', data, offset + 1)
        if control in result or revision == 0:
            raise RuntimeError('Malformed settings record')
        result[control] = (age, revision, value)
    return result


def routing(data):
    if (len(data) != 32 or data[:2] != b'\x01\x20' or data[19] != 0 or
            not struct.unpack_from('<I', data, 4)[0] or data[18] not in (0, 1, 2)):
        raise RuntimeError('Malformed routing snapshot')
    return data


class Unconfirmed(RuntimeError):
    pass


class SettingsClient:
    def __init__(self, device):
        self.device = device
        self.status = device.get(2)
        self.generation = struct.unpack_from('<I', self.status, 8)[0]

    def read(self, extended=False):
        if not struct.unpack_from('<H', self.status, 42)[0] & 16:
            raise RuntimeError('Firmware does not advertise typed settings support')
        if extended:
            try:
                return snapshot(typed_request(self.device, b'\x02\x01', self.generation))
            except Unsupported:
                pass
            except RequestRejected as error:
                if error.code != 1:
                    raise
        return snapshot(typed_request(self.device, b'\x02', self.generation))

    def charge_to_full(self):
        session = read_battery_state(self.device, self.generation).control_session
        model, version1, version3 = AttSettings(self.device, self.generation).firmware_fields()
        if model not in PRO3_MODELS or airpods_catalog.public_build(version1, version3) != '9B47':
            raise Unsupported('Charge to Full requires AirPods Pro 3 running 9B47')
        setting = self.read(extended=True).get(SETTINGS['optimized-charging'][0])
        if setting is None or setting[2] != TOGGLE['on']:
            raise RuntimeError('Optimized charging must already be reported as on')
        start, ns = divmod(time.time_ns(), 1_000_000_000)
        end = start + 4 * 3600
        if start <= 0 or end > 0xffffffff:
            raise RuntimeError('The computer clock is outside the AirPods charging window range')
        stamp = datetime.fromtimestamp(start, timezone.utc).isoformat(timespec='seconds').encode('ascii')
        request = struct.pack('<BIIIH', FEATURES['charge_to_full'], session, start, ns // 1000, len(stamp)) + stamp
        try:
            result = typed_request(self.device, request, self.generation)
        except Unsupported:
            raise
        except (OSError, RuntimeError) as error:
            if isinstance(error, RequestRejected) and error.code in (1, 2, 3):
                raise
            raise Unconfirmed(f'Charge request interrupted. Some steps may have been sent. {error}') from error
        if len(result) != 1 or result[0] > 3:
            raise Unconfirmed('Missing or invalid charge request receipt')
        if result[0] != 3:
            raise Unconfirmed(f'Charge request interrupted after {result[0]} of 3 packets. No automatic retry.')
        return datetime.fromtimestamp(end, timezone.utc).isoformat(timespec='seconds')

    def game(self, enabled=None):
        def read(data):
            if (len(data) != 20 or data[0] != 1 or data[12] not in (0, 1) or
                    data[13] > 6 or data[14] > 2 or data[15] & ~15):
                raise RuntimeError('Malformed audio profile status')
            return data
        current = read(typed_request(self.device, b'\x09', self.generation))
        if enabled is None:
            label = ('off', 'waiting for playback', 'unconfirmed', 'on', 'failed', 'unsupported', 'turning off')[current[13]]
            return f'game-mode: {label} (requested {"on" if current[12] else "off"})'
        if not self.status[7] & 2 or self.status[7] & 16 or current[15] & 4:
            raise RuntimeError('Settings must be ready and microphone use stopped')
        if enabled and not current[15] & 8:
            raise Unsupported('Game Mode is unavailable on this connection')
        if current[12] == enabled and current[13] == (3 if enabled else 0):
            return f'game-mode: {"on" if enabled else "off"} (already confirmed; no write sent)'
        attempted = False
        try:
            attempted = True
            current = read(typed_request(self.device, bytes((4, enabled)), self.generation))
            until = time.monotonic() + 8
            while True:
                if current[12] != enabled:
                    raise RuntimeError('Game Mode choice was superseded')
                if current[13] == (3 if enabled else 0):
                    return f'game-mode: {"on" if enabled else "off"} (confirmed)'
                if enabled and current[13] == 1 and not current[15] & 2:
                    return 'game-mode: on requested; waiting for playback (not yet active)'
                if current[13] in (4, 5) or time.monotonic() >= until:
                    raise RuntimeError('Game Mode did not confirm')
                time.sleep(.1)
                try:
                    current = read(typed_request(self.device, b'\x09', self.generation))
                except RequestRejected as error:
                    # The SET was accepted. Poll its status without repeating it.
                    if error.code != 2:
                        raise Unconfirmed(f'Game Mode confirmation read failed: {error}') from error
        except RequestRejected as error:
            if error.code in (1, 2, 4):
                raise
            raise Unconfirmed(f'Game Mode not confirmed: {error}. Read get game-mode before retrying.') from error
        except Unsupported:
            raise
        except (OSError, RuntimeError) as error:
            if attempted:
                raise Unconfirmed(f'Game Mode not confirmed: {error}. Read get game-mode before retrying.') from error
            raise

    def restart_audio(self):
        request_id = secrets.randbelow(0xffffffff) + 1
        feature = FEATURES['restart_audio']
        action = LAYOUTS['restart_audio']['groups']['action']
        layout = LAYOUTS['restart_audio_status']
        phase = layout['groups']['phase']
        token = struct.pack('<I', request_id)
        deadline = time.monotonic() + 10
        first_request = True
        while True:
            starting = first_request
            first_request = False  # A lost Start receipt may still have restarted audio.
            if not starting:
                if time.monotonic() >= deadline:
                    raise Unconfirmed('The dongle could not confirm that audio restarted')
                time.sleep(.15)
            try:
                operation = action['start'] if starting else action['query']
                reply = typed_request(self.device, bytes((feature, operation)) + token, self.generation)
            except Unsupported:
                raise
            except RequestRejected as error:
                if starting and error.code not in (5, 6):
                    raise
                if error.code not in (2, 5, 6):
                    raise Unconfirmed(f'Audio restart status unavailable: {error}') from error
                continue
            except OSError:
                continue
            except RuntimeError as error:
                if not starting:
                    raise Unconfirmed(f'Audio restart status unavailable: {error}') from error
                continue
            if (len(reply) != layout['size'] or reply[0] != layout['version'] or reply[2] not in (1, 2) or
                    reply[3] or reply[4:] != token or reply[1] not in phase.values() or reply[1] == phase['idle']):
                raise Unconfirmed('Audio restart returned an invalid status')
            if reply[1] == phase['submitted']:
                source = 'USB' if reply[2] == 1 else 'Bluetooth relay'
                return f'Audio restarted on {source}. The dongle submitted a new AAC-ELD audio packet.'
            if reply[1] == phase['cancelled']:
                raise Unconfirmed('Audio restart cancelled because the playback route changed')
            if reply[1] == phase['unconfirmed']:
                raise Unconfirmed('The dongle could not confirm that audio restarted')

    def set(self, name, value):
        control = SETTINGS[name][0]
        if not self.status[7] & 2:
            raise RuntimeError('AirPods settings connection is not ready')
        if self.status[7] & 16:
            raise RuntimeError('Stop microphone use before changing AirPods settings')
        extended = control in EXTENDED_SETTINGS
        before = self.read(extended).get(control)
        gain_swipe = name == 'gain-swipe'
        if gain_swipe:
            # A silent previous write can leave the opposite value in the cache.
            if before is None or before[2] not in TOGGLE.values():
                raise RuntimeError('A valid gain-swipe report is required before changing this setting')
        elif before and before[2] == value:
            return f'{name}: {decode(name, value)} (already reported, {before[0]} ms old; no write sent)'
        try:
            reply = typed_request(self.device, bytes((1, control)) + struct.pack('<I', value), self.generation)
            if reply:
                raise RuntimeError('Unexpected setting-write response')
        except Unsupported:
            raise
        except RequestRejected as error:
            if error.code in (1, 2, 4):
                raise
            raise Unconfirmed(f'{name}: change not confirmed: {error}. Read it again before retrying.') from error
        except (OSError, RuntimeError) as error:
            raise Unconfirmed(f'{name}: change not confirmed: {error}. It may have applied; read it again before retrying.') from error
        try:
            if gain_swipe:
                current = self.read(extended).get(control)
                status = self.device.get(2)
                if not status[7] & 2 or status[8:18] != self.status[8:18]:
                    raise SessionChanged('AirPods settings connection changed')
                advance = (current[1] - before[1]) & 0xffffffff if current else 0
                if not 0 < advance < 0x80000000:
                    return f'{name}: {decode(name, value)} (sent, no fresh AirPods report)'
                if current[2] != value:
                    raise RuntimeError(f'AirPods reported {decode(name, current[2])}')
                return f'{name}: {decode(name, value)} (confirmed by AirPods)'
            until = time.monotonic() + 5
            while time.monotonic() < until:
                current = self.read(extended).get(control)
                if current and (before is None or current[1] != before[1]) and current[2] == value:
                    return f'{name}: {decode(name, value)} (confirmed by AirPods)'
                time.sleep(.1)
        except (OSError, RuntimeError) as error:
            raise Unconfirmed(f'{name}: change not confirmed: {error}. It may have applied; read it again before retrying.') from error
        raise Unconfirmed(f'{name}: sent, but no fresh matching device report. It may have applied; use get {name} before retrying.')

    def basic(self, opcode, replace=False):
        target = self.device.get(2)[8:18]
        with getattr(self.device, 'transaction', nullcontext)():
            return self._basic_locked(opcode, replace, target)

    def _basic_locked(self, opcode, replace, target):
        before = self.device.get(2)
        if before[8:18] != target:
            raise RuntimeError('Pico connection or saved AirPods changed while waiting; no command sent')
        capability = 4 if opcode == 4 else 1
        if not struct.unpack_from('<H', before, 42)[0] & capability:
            if opcode == 4:
                raise Unsupported('This firmware has no Bluetooth relay. Pair the phone directly with the AirPods.')
            raise Unsupported('Firmware does not support this connection command')
        if opcode == 2 and any(before[12:18]) and before[12:18] != b'\xff' * 6 and not replace:
            raise RuntimeError('AirPods are already saved. Use connect, or pair airpods --replace to replace their bond.')
        if opcode in (2, 4) and before[7] & (4 | 8 | 16 | 64):
            raise RuntimeError('Pause playback and stop microphone use before pairing (no changes sent).')
        if opcode == 1 and (not any(before[12:18]) or before[12:18] == b'\xff' * 6):
            raise RuntimeError('No saved AirPods; use pair airpods first')
        sequence = (struct.unpack_from('<I', before, 36)[0] + 1) & 0xffffffff or 1
        request = bytearray(64)
        request[:7] = before[:7]
        request[7] = opcode
        request[8:18] = before[8:18]
        struct.pack_into('<I', request, 18, sequence)
        try:
            self.device.set(request)
            until = time.monotonic() + 4
            while time.monotonic() < until:
                current = self.device.get(2)
                received = struct.unpack_from('<I', current, 36)[0]
                if received == sequence and current[41] == opcode:
                    result = current[40]
                    if result == 1:
                        return
                    if result == 4:
                        raise Unsupported('Firmware rejected this connection command as unsupported')
                    if opcode == 2 and result == 2:
                        raise Unconfirmed('AirPods pairing setup was busy or failed after changing state. Inspect status before retrying.')
                    if result in (2, 3, 5, 6):
                        raise RequestRejected({2: 2, 3: 3, 5: 4, 6: 1}[result])
                    break
                if current[8:18] != before[8:18] or received != struct.unpack_from('<I', before, 36)[0]:
                    break
                time.sleep(.01)
        except (Unsupported, RequestRejected, Unconfirmed):
            raise
        except (OSError, RuntimeError) as error:
            raise Unconfirmed(f'Connection request not confirmed: {error}. It may have applied; inspect status before retrying.') from error
        raise Unconfirmed('Connection request sent, but its receipt was lost or timed out. Inspect status before retrying.')

    def pair(self, target, replace=False):
        self.basic(2 if target == 'airpods' else 4, replace)
        if target == 'phone':
            return 'Phone pairing window opened for 120 seconds. Pair AirPods Dongle in the phone Bluetooth settings.'
        return 'AirPods pairing started; not yet paired. Leave both buds in the open case, flashing white.'

    def connection(self, connect):
        status = self.device.get(2)
        if not struct.unpack_from('<H', status, 42)[0] & 512:
            if not connect:
                raise Unsupported('Disconnect requires newer firmware with routing support; no changes sent')
            self.basic(1)
            return 'AirPods connection requested; not yet confirmed. Use status to check the connection.'
        before = routing(typed_request(self.device, b'\x14'))
        peer = bytes(before[12:18])
        if not any(peer) or peer == b'\xff' * 6 or peer != status[12:18]:
            raise RuntimeError('No matching saved AirPods; use pair airpods first')
        complete = (lambda flags: flags & 0x7f == 0x63) if connect else (lambda flags: flags & 0x7e == 8)
        if complete(before[2]):
            return 'AirPods already connected and audio ownership confirmed.' if connect else 'AirPods already disconnected; automatic reconnect is held off.'
        revision = (struct.unpack_from('<I', before, 4)[0] + 1) & 0xffffffff or 1
        nonce = secrets.randbits(32) or 1
        if nonce == struct.unpack_from('<I', before, 28)[0]:
            nonce = (nonce + 1) & 0xffffffff or 1
        action = 2 if connect else 1
        # A release/acquire can change the session during its reply. Recover only its exact receipt, never resend it.
        payload = bytes((21, int(connect))) + before[4:8] + struct.pack('<I', nonce)
        try:
            current = routing(typed_request(self.device, payload))
        except Unsupported:
            raise
        except RequestRejected as error:
            if error.code in (1, 2, 3, 4):
                raise
            current = None
        except (OSError, RuntimeError):
            current = None
        until = time.monotonic() + 12
        # Connecting or releasing can replace the control-only USB device
        # with its audio personality or vice versa. Reopen for reads only.
        serial = getattr(self.device, 'serial', None)
        reader = self.device
        standby = False
        try:
            while time.monotonic() < until:
                if reader is None:
                    time.sleep(.15)
                    try:
                        reader = Hid(serial)
                    except (OSError, RuntimeError):
                        continue
                    if reader.serial != serial:
                        raise RuntimeError('The original Pico did not return')
                if current is None:
                    try:
                        current = routing(typed_request(reader, b'\x14'))
                    except (SessionChanged, RequestRejected) as error:
                        # The accepted action can change generation during a status
                        # page, too. Retry only the read and still match the full receipt.
                        if isinstance(error, RequestRejected) and error.code not in (2, 3):
                            raise
                        time.sleep(.1)
                        continue
                    except OSError:
                        if not serial:
                            raise
                        if reader is not self.device:
                            reader.close()
                        reader = None
                        continue
                if (current[12:18] != peer or struct.unpack_from('<I', current, 4)[0] != revision or
                        current[18] != action or struct.unpack_from('<I', current, 28)[0] != nonce):
                    raise RuntimeError('Matching routing receipt is missing or was replaced')
                if complete(current[2]):
                    return 'AirPods connected; audio ownership confirmed.' if connect else 'AirPods disconnected; automatic reconnect held off until Connect, a button press or reboot.'
                # The media link and control channel can both return while another host owns audio.
                standby = connect and current[2] & 0x7f == 0x61
                current = None
                time.sleep(.1)
        except (OSError, RuntimeError) as error:
            raise Unconfirmed(f'Connection change not confirmed: {error}. It may have applied; inspect status before retrying.') from error
        finally:
            if reader is not None and reader is not self.device:
                reader.close()
        if standby and reader is not None:
            raise Unconfirmed('AirPods connected in standby. Audio ownership is unconfirmed. Pause other sources and start playback on this host.')
        raise Unconfirmed('Connection request sent, but its final state was not confirmed. Inspect status before retrying.')

    def firmware(self):
        try:
            reply = typed_request(self.device, b'\x18')
        except Unsupported as error:
            raise Unsupported('Firmware version not reported: this firmware is older than the version report') from error
        if len(reply) != 6 or reply[0] != 1 or reply[5] > 1:
            raise RuntimeError('Malformed firmware version response')
        version = f'{reply[1]}.{reply[2]}.{struct.unpack_from("<H", reply, 3)[0]}'
        return f'Firmware: {version}' + (' (experimental radio0076)' if reply[5] else '')

    def game_buffer(self, milliseconds=None):
        if milliseconds is not None and milliseconds not in GAME_BUFFER_MS.values():
            raise ValueError(value_help('game-buffer'))
        if not struct.unpack_from('<H', self.status, 42)[0] & 16:
            raise Unsupported('Game buffer requires newer dongle firmware. No changes sent.')

        def request(*args):
            payload = bytes((FEATURES['game_buffer'], *args))
            try:
                reply = typed_request(self.device, payload, self.generation)
            except RequestRejected as error:
                if error.code == RPC_ERRORS['busy']:
                    raise RequestRejected(error.code, 'Pause playback and microphone use, then wait for the dongle '
                                          'to settle. If still busy, close the player or stop spatial audio.') from error
                raise
            if (len(reply) != GAME_BUFFER['size'] or reply[0] != GAME_BUFFER['version'] or
                    reply[1] not in GAME_BUFFER_MS.values()):
                raise RuntimeError('Malformed game-buffer response')
            return reply[1]

        # Probe this optional feature before writing, even on firmware that supports Game Mode.
        try:
            current = request()
        except Unsupported as error:
            raise Unsupported('Game buffer unavailable. Check dongle firmware and saved settings. No changes sent.') from error
        if milliseconds is None:
            return f'game-buffer: {current} ms'
        if milliseconds == current:
            return f'game-buffer: {current} ms (unchanged, no write sent)'
        accepted = False
        try:
            saved = request(milliseconds)
            accepted = True
            if saved != milliseconds or request() != milliseconds:
                raise RuntimeError('Saved target did not match the request')
        except (OSError, RuntimeError) as error:
            if not accepted and (isinstance(error, Unsupported) or
                                 isinstance(error, RequestRejected) and error.code in (1, 2, 3, 4)):
                raise
            raise Unconfirmed(f'Game buffer unconfirmed. {error}. Run get game-buffer before retrying.') from error
        return f'game-buffer: {saved} ms (saved and verified)'

    def reconnect_policy(self, mode):
        def decode_policy(reply):
            if len(reply) != 2 or reply[0] != 1 or reply[1] not in (0, 1):
                raise RuntimeError('Malformed reconnect-policy response')
            return ('manual', 'auto')[reply[1]]

        if not struct.unpack_from('<H', self.device.get(2), 42)[0] & 16:
            raise Unsupported('Reconnect policy requires newer firmware; no changes sent')
        try:
            current = decode_policy(typed_request(self.device, b'\x17'))
        except Unsupported as error:
            raise Unsupported('Reconnect policy unavailable: firmware may need updating or its saved configuration is unreadable; no changes sent') from error
        if mode is None:
            return f'Reconnect policy: {current}'
        if mode == current:
            return f'Reconnect policy: {current} (no change needed; no write sent)'
        try:
            confirmed = decode_policy(typed_request(self.device, bytes((23, int(mode == 'auto')))))
            if confirmed != mode:
                raise RuntimeError('Reconnect policy did not match the requested value')
        except Unsupported:
            raise
        except RequestRejected as error:
            if error.code in (1, 2, 3, 4):
                raise
            raise Unconfirmed(f'Reconnect policy not confirmed: {error}. Query reconnect-policy before retrying.') from error
        except (OSError, RuntimeError) as error:
            raise Unconfirmed(f'Reconnect policy not confirmed: {error}. Query reconnect-policy before retrying.') from error
        return f'Reconnect policy: {confirmed} (saved and verified)'


def status_snapshot(device, generation, feature):
    data = typed_request(device, bytes((FEATURES[feature],)), generation)
    layout = LAYOUTS[feature]
    if len(data) != layout['size'] or data[0] != layout['version']:
        raise RuntimeError(f'Invalid {feature} response')
    result = {key: int.from_bytes(data[at:at+size], 'little')
              for key, (at, size) in layout['fields'].items()}
    if result.pop('reserved'):
        raise RuntimeError(f'Invalid {feature} response')
    if feature == 'primary_status':
        if result['primary'] not in (1, 2) or not result['generation'] or not result['control_session']:
            raise RuntimeError('Waiting for primary earbud identification')
    elif feature == 'motion_status':
        if result['advertised_valid'] > 1:
            raise RuntimeError('Invalid motion status')
        if not result['advertised_valid']:
            result['advertised'] = None
    elif (result['running'] > 1 or result['owner'] > 2 or
          (result['running'] and (not result['owner'] or not result['mic_session']))):
        raise RuntimeError('Invalid mic-timing response')
    return result


def parser():
    result = argparse.ArgumentParser(description=__doc__, epilog='Close NTPods or other HID control clients before using control commands.')
    result.add_argument('--serial', help='select one Pico by its USB serial; required when multiple dongles are attached')
    commands = result.add_subparsers(dest='command', required=True)
    help_command = commands.add_parser('help', help='show commands or help for a setting')
    help_command.add_argument('topic', nargs='?', help='command or setting name')
    commands.add_parser('status', help='show connection, codec and batteries without changing settings')
    stems = commands.add_parser('stems', allow_abbrev=False, help='read or assign each triple press',
                               description='With NTPods running, show or save triple presses for the selected pair. '
                                           'On Linux or without NTPods, use --run for a foreground USB listener.')
    stems.add_argument('--left', choices=airpods_stems.ACTIONS, help='left triple press')
    stems.add_argument('--right', choices=airpods_stems.ACTIONS, help='right triple press')
    stems.add_argument('--run', action='store_true', help='use USB until Ctrl+C, with NTPods closed. An omitted side keeps Previous Track.')
    battery = commands.add_parser('battery', help='read detailed AirPods charging states and report ages',
                                  description='Read current-session AACP battery reports, including Optimized Charge Limit and Optimized Battery Charging. Requires firmware with detailed battery-state support; no settings are changed.')
    battery.add_argument('--json', action='store_true', help='include raw percentages, status bytes and receipt revisions as JSON')
    commands.add_parser('motion-status', help='show motion counts and primary bud without starting tracking')
    commands.add_parser('mic-timing', help='show current or last high-quality microphone timing without opening the mic',
                        description='Read one JSON snapshot for this AirPods connection. No audio samples are read. '
                                    'The 180-tick reference comes from Pro 3 firmware 9B47. '
                                    'Changes in timestamp spacing alone do not prove audio loss.')
    commands.add_parser('charge-to-full', help='request four hours of full charging on AirPods Pro 3 (9B47)',
                        description='Requires optimized charging already on. Uses the computer clock. '
                                    'Sends the clock, clears the current prediction and requests four hours of full charging. '
                                    'The permanent setting stays on. Check battery readings for the actual result.')
    backup = commands.add_parser('hearing-backup', allow_abbrev=False,
                                 help='save or compare the current Pro 3 hearing profile (9B47)',
                                 description='Read only. Keep the unencrypted file private. Existing files are never replaced.')
    backup.add_argument('file', help='path to the pair-specific binary profile')
    backup.add_argument('--compare', action='store_true', help='compare with an existing file without writing it')
    commands.add_parser('saved-diagnostics', help='read stored per-ear results on Pro 2, AirPods 4 ANC or Pro 3 (9B47)',
                        description='Read saved component flags or ANC values. This does not run a self-check or change a hearing profile.')
    commands.add_parser('receiver-report', help='read an offered Pro 3 diagnostic report without saving or consuming it',
                        description='Pause audio and microphone use. Shows recognized 9B47 receiver and battery fields from one primary offer. '
                                    'Reports can describe earlier sessions. No raw file or completion request.')
    mtic = commands.add_parser('collect-mtic', allow_abbrev=False, help='save one pending primary-earbud diagnostic report',
                               description='Pause audio and microphone use first. By default, save the validated report and close without sending completion. The file may contain private diagnostic data. No firmware is offered or installed.')
    mtic.add_argument('file', help='new local .bin file for the validated raw report')
    mtic.add_argument('--finish', action='store_true',
                      help='send completion after saving the file. This may consume the pending report, even for an unknown event or firmware version.')
    commands.add_parser('settings', help='list cached scalar setting values and their report ages')
    pair = commands.add_parser('pair', help='start AirPods pairing',
                               description='Pair new AirPods. Pause playback and microphone use first. Use connect for an existing AirPods bond. The phone target requires legacy relay firmware.')
    pair.add_argument('target', nargs='?', default='airpods', choices=('airpods', 'phone'))
    pair.add_argument('--replace', action='store_true', help='AirPods only: erase the saved AirPods bond before pairing its replacement')
    commands.add_parser('connect', help='explicitly reconnect to the saved AirPods and request audio ownership',
                        description='Reconnect using the saved AirPods bond, without pairing again. This explicit request can reclaim audio from another host. New firmware confirms audio ownership; older firmware confirms only that the request was accepted.')
    commands.add_parser('disconnect', help='release AirPods and hold automatic reconnect off until Connect, a button press or reboot',
                        description='Release the AirPods without erasing pairing. Automatic reconnect stays held off until Connect, a button press or reboot, including when the saved policy is Auto. Requires firmware with routing support.')
    commands.add_parser('restart-audio', help='restart the owned AAC-ELD audio stream once',
                        description='Leave USB music playing and close microphone input. Waits for the first new audio packet on the same connection.')
    commands.add_parser('firmware', help='show the running firmware version (new firmware)',
                        description='Read the version of the firmware the dongle is running. Read-only; older firmware rejects it without changes.')
    commands.add_parser('case-firmware', help='read the AirPods Pro 3 charging case firmware version',
                        description='Ask the connected AirPods Pro 3 for a fresh charging case version. Close microphone input before reading.')
    check = commands.add_parser('check-update', help="check Apple's firmware catalog for AirPods Pro 2, Pro 3, 4 or 5")
    check.add_argument('--verify-download', action='store_true',
                       help='download the official archive temporarily and verify its size, SHA-256, model and build')
    update = commands.add_parser('update-firmware', allow_abbrev=False,
                                 help='install or verify AirPods earbud or case firmware over USB',
                                 description='Pause audio and microphone use. Keep the case powered and start with the lid open. '
                                             'Supports Pro 3 and, experimentally, both variants of Pro 2, AirPods 4 and AirPods 5.')
    update.add_argument('--case-only', action='store_true',
                        help='target only the charging case. Installing on Pro 2 or Pro 3 sends case signing identifiers, '
                             'a nonce hash and image measurements to Apple. A Pro 3 case update may consume a pending diagnostic report.')
    target = update.add_mutually_exclusive_group(required=True)
    target.add_argument('--install', action='store_true', help="install the latest verified package from Apple's catalog")
    target.add_argument('--verify-build', metavar='BUILD', help='check installed versions without offering an update')
    policy = commands.add_parser('reconnect-policy', help='read or save manual/automatic reconnect behavior (new firmware)',
                                 description='Read the reconnect policy, or change it while playback, microphone use and connection transitions are idle. Manual is the default: use Connect or one button press. Auto explicitly allows reclaiming AirPods from another host on subsequent eligible attempts. A Disconnect hold overrides Auto until Connect, a button press or reboot. Older firmware rejects policy commands without changes.')
    policy.add_argument('mode', nargs='?', choices=('manual', 'auto'), help='omit to read; auto may interrupt another host')
    get = commands.add_parser('get', help='read one reported setting')
    get.add_argument('setting', choices=SETTING_NAMES)
    set_command = commands.add_parser('set', help='change one setting and check for device confirmation')
    set_command.add_argument('setting', choices=SETTING_NAMES)
    set_command.add_argument('value', help='named value; use help SETTING to see accepted values')
    return result, commands.choices


def main(argv=None):
    cli, commands = parser()
    args = cli.parse_args(argv)
    if args.command == 'help':
        if args.topic in SETTING_NAMES:
            print(f'{args.topic}: {value_help(args.topic)}')
            print(f'Get: airpods.py get {args.topic}\nSet: airpods.py set {args.topic} VALUE')
            if args.topic == 'game-buffer':
                print('Saved Game Mode receiver target in milliseconds (default 60). Pause playback and microphone use before saving.')
        elif args.topic in commands:
            commands[args.topic].print_help()
        elif args.topic is None:
            cli.print_help()
            print('\nSettings:')
            for name in SETTING_NAMES:
                print(f'  {name}: {value_help(name)}')
            print('\nExamples:\n  airpods.py connect\n  airpods.py pair airpods\n  airpods.py disconnect\n  airpods.py reconnect-policy manual\n  airpods.py get mode\n  airpods.py set mode transparency\n  airpods.py set ear-detection on')
        else:
            cli.error('unknown help topic: ' + args.topic)
        return 0
    if args.command == 'pair' and args.target == 'phone' and args.replace:
        cli.error('--replace applies only to pair airpods')
    if args.command == 'set':
        try:
            value = encode(args.setting, args.value)
        except ValueError as error:
            cli.error(f'{args.setting}: expected {error}')
    device = None
    try:
        if args.command == 'stems':
            if not args.run:
                print(airpods_stems.describe(airpods_stems.ntpods(args.serial, args.left, args.right)))
                return 0
            pair = args.left or airpods_stems.PREVIOUS, args.right or airpods_stems.PREVIOUS
            if pair == (airpods_stems.PREVIOUS, airpods_stems.PREVIOUS):
                cli.error('Both stems already use Previous Track without a listener. Choose at least one shortcut for --run.')
            airpods_stems.require_standalone()
            device = Hid(args.serial)
            try:
                airpods_stems.listen(SettingsClient(device), pair)
            except KeyboardInterrupt:
                print('Stopped listening for triple presses.')
            return 0
        device = Hid(args.serial)
        client = SettingsClient(device)
        if args.command == 'status':
            data = client.status
            print('AirPods: ' + ('connected' if data[7] & 1 else 'disconnected'))
            print('Settings: ' + ('ready' if data[7] & 2 else 'not ready'))
            print('Codec: ' + {0: 'unknown', 1: 'SBC', 2: 'AAC', 3: 'AAC-ELD'}.get(data[23], 'unknown'))
            for label, raw in zip(('left', 'right', 'case'), data[19:22]):
                print(f'Battery {label}: ' + (f'{raw}%' if raw <= 100 else 'unknown'))
        elif args.command == 'battery':
            batteries = read_battery_state(device, client.generation)
            print(json.dumps(batteries.as_dict(), indent=2) if args.json else batteries.describe())
        elif args.command in ('motion-status', 'mic-timing'):
            feature = args.command.replace('-', '_')
            print(json.dumps(status_snapshot(device, client.generation, feature), indent=2))
        elif args.command == 'charge-to-full':
            end = client.charge_to_full()
            print(f'Sent all three packets requesting full charging until {end}. Charging is unconfirmed.')
        elif args.command == 'hearing-backup':
            matches = airpods_hearing.hearing_backup(
                AttSettings(device, client.generation), lambda: status_snapshot(device, client.generation, 'primary_status'),
                lambda: client.read(extended=True).get(SETTINGS['gain-swipe'][0]), args.file, compare=args.compare)
            if not matches:
                print('One or more hearing settings differ. Nothing was changed.', file=sys.stderr)
                return 3
            print('Saved profile matches the connected pair.' if args.compare else
                  'Saved and verified the hearing profile. Keep this unencrypted file private.')
        elif args.command == 'saved-diagnostics':
            att = AttSettings(device, client.generation)
            print(json.dumps(airpods_hearing.saved_diagnostics(
                att, lambda: status_snapshot(device, client.generation, 'primary_status')), indent=2))
        elif args.command == 'receiver-report':
            from airpods_mtic import collect
            print(json.dumps(collect(device, client.generation, bytes(client.status[12:18])), indent=2))
        elif args.command == 'collect-mtic':
            from airpods_mtic import collect
            print(json.dumps(collect(device, client.generation, bytes(client.status[12:18]), args.file,
                                     finish=args.finish), indent=2))
        elif args.command in ('get', 'set') and args.setting == 'loud-sound-reduction':
            att = AttSettings(device, client.generation)
            if args.command == 'get':
                print('loud-sound-reduction: ' + ('on' if att.get_loud_sound_reduction() else 'off'))
            else:
                changed = att.set_loud_sound_reduction(value)
                print(f'loud-sound-reduction: {args.value} (' + ('confirmed by AirPods)' if changed else 'already read; no write sent)'))
        elif args.command in ('get', 'set') and args.setting == 'game-mode':
            print(client.game(value if args.command == 'set' else None))
        elif args.command in ('get', 'set') and args.setting == 'game-buffer':
            print(client.game_buffer(value if args.command == 'set' else None))
        elif args.command in ('get', 'set') and args.setting in PARAMETERS:
            hearing = HearingSettings(device, client.generation)
            if args.command == 'get':
                result = hearing.get(args.setting)
                rendered = ('on' if result else 'off') if type(result) is bool else str(result)
                print(f'{args.setting}: {rendered}')
            else:
                changed = hearing.set(args.setting, value)
                print(f'{args.setting}: {args.value} (' + ('confirmed by AirPods)' if changed else 'already read; no write sent)'))
        elif args.command == 'set':
            print(client.set(args.setting, value))
        elif args.command == 'pair':
            print(client.pair(args.target, args.replace))
        elif args.command in ('connect', 'disconnect'):
            print(client.connection(args.command == 'connect'))
        elif args.command == 'restart-audio':
            print(client.restart_audio())
        elif args.command == 'reconnect-policy':
            print(client.reconnect_policy(args.mode))
        elif args.command == 'firmware':
            print(client.firmware())
        elif args.command == 'case-firmware':
            print('Charging case firmware: ' + AttSettings(device, client.generation).case_firmware())
        elif args.command == 'check-update':
            att = AttSettings(device, client.generation)
            model, version1, version3 = att.firmware_fields()
            family = airpods_catalog.family_for_model(model)
            build = airpods_catalog.public_build(version1, version3)
            try:
                installed = airpods_catalog.release_order(build)
            except ValueError as error:
                raise RuntimeError('The earbuds did not report a comparable public release build') from error
            print(f'{family.name} ({model}), reported earbud firmware: {build}')
            if model in PRO3_MODELS:
                try:
                    print('Charging case firmware: ' + att.case_firmware() + ' (reported separately)')
                except (CaseFirmwareUnavailable, Unsupported) as error:
                    print(f'Charging case firmware unavailable: {error}')
            asset = airpods_catalog.latest_asset(airpods_catalog.fetch_catalog(family), family)
            print(f'Apple earbud catalog: {asset.build}')
            available = airpods_catalog.release_order(asset.build)
            if available > installed:
                if not asset.has_archive_metadata:
                    raise RuntimeError('Catalog entry lacks a verifiable AirPods archive')
                print('A newer earbud release is available.')
            elif available == installed:
                print('The reported earbud build matches the latest catalog release.')
            else:
                print('The reported earbud build is newer than the latest catalog release.')
            if args.verify_download:
                airpods_catalog.verify_download(asset)
                print(f'Verified the temporary Apple archive: size, SHA-256, {family.name} bundle and build.')
        elif args.command == 'update-firmware':
            import airpods_update
            target = 'the charging case' if args.case_only else 'both earbuds'
            if args.install:
                verified = airpods_update.install(device, case_only=args.case_only)
            else:
                verified = airpods_update.verify(device, args.verify_build, case_only=args.case_only)
            if not verified:
                if args.install:
                    option = '--case-only ' if args.case_only else ''
                    print(f'Installation is unconfirmed. Reconnect and use update-firmware {option}--verify-build BUILD '
                          f'to check {target}.', file=sys.stderr)
                else:
                    print(f'Build {args.verify_build} could not be verified as active on {target}.', file=sys.stderr)
                return 3
            print('The charging case reports the requested active firmware build.' if args.case_only else
                  'Both earbuds report the requested active firmware build.')
        else:
            values = client.read(args.command == 'settings' or SETTINGS[args.setting][0] in EXTENDED_SETTINGS)
            for name in ([args.setting] if args.command == 'get' else SETTINGS):
                record = values.get(SETTINGS[name][0])
                if record is None:
                    print(f'{name}: unknown (not reported; may be unsupported)')
                    if args.command == 'get':
                        return 1
                else:
                    print(f'{name}: {decode(name, record[2])} (report age {record[0]} ms)')
        return 0
    except (Unconfirmed, AttUnconfirmed) as error:
        print(str(error), file=sys.stderr)
        return 3
    except (OSError, RuntimeError) as error:
        print(f'Error: {error}', file=sys.stderr)
        return 1
    finally:
        if device is not None:
            device.close()


if __name__ == '__main__':
    sys.exit(main())
