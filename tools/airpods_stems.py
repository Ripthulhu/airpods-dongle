"""Per-pair NTPods shortcuts or one foreground USB listener for triple presses."""
import json
import re
import secrets
import struct
import sys
import time

from airpods_hearing import HearingSettings, HearingReportsPending
from audio_diagnostics import RequestRejected, typed_request
from dongle_protocol import FEATURES, LAYOUTS, SETTINGS

PREVIOUS = 'previous'
HEARING = 'hearing-aid'
CONVERSATION = 'conversation-awareness'
ACTIONS = (PREVIOUS, HEARING, CONVERSATION)
# Keep existing NTPods preferences stable, including the two original presets.
MAPPINGS = {(left, right): f"{left.split('-')[0]}_{right.split('-')[0]}"
            for left in ACTIONS for right in ACTIONS}
MAPPINGS.update({(PREVIOUS, PREVIOUS): 'native', (HEARING, CONVERSATION): 'hearing_aid_left',
                 (CONVERSATION, HEARING): 'hearing_aid_right'})
KEY = 'stem_shortcuts'


def describe(pair):
    return f'Left: {pair[0]}\nRight: {pair[1]}'


def _target(state, serial):
    if (not isinstance(state, dict) or state.get('present') is not True or
            state.get('ambiguous') or state.get('selected') is not True or
            (serial and state.get('serial') != serial)):
        raise RuntimeError('Select the requested dongle in NTPods first')
    pair = state.get('paired_device_id')
    if not isinstance(pair, str) or not re.fullmatch('[a-fA-F0-9]{12}', pair) or int(pair, 16) in (0, 0xffffffffffff):
        raise RuntimeError('NTPods has no selected AirPods pair')
    ids = tuple(state.get(k) for k in ('session', 'generation', 'pair_token'))
    if not all(type(v) is int and v > 0 for v in ids):
        raise RuntimeError('Wait for a current dongle connection in NTPods')
    return pair.lower(), state.get('serial'), ids


def _pair_from(records):
    if not isinstance(records, list) or not all(isinstance(item, dict) for item in records):
        raise RuntimeError('Malformed NTPods preferences')
    matches = [r for r in records if r.get('key') == KEY]
    if not matches:
        return PREVIOUS, PREVIOUS
    if len(matches) == 1 and matches[0].get('origin') == 'pc':
        for pair, word in MAPPINGS.items():
            if matches[0].get('value') == word:
                return pair
    raise RuntimeError('Unknown NTPods stem mapping. No changes made.')


def configure(events, send, serial, left, right):
    """Use the same preference store and write confirmation as WinUI."""
    target = desired = receipt = None
    request_id = secrets.randbits(63) or 1
    for event in events:
        kind = event.get('event')
        if kind == 'state':
            current = _target(event.get('dongle'), serial)
            if target is None:
                target = current
                send({'cmd': 'companion_status'})
            elif target != current:
                raise RuntimeError('The selected dongle or AirPods changed. Check the assignments again.')
        if target is None:
            continue
        if (kind == 'command_result' and desired and event.get('request_id') == request_id
                and event.get('command') == 'companion_set_preference'):
            if event.get('ok') is not True:
                raise RuntimeError('NTPods declined this mapping. Check the available features for this pair.')
            receipt = True
        if kind == 'companion_preferences':
            prefs = event.get('preferences')
            if not isinstance(prefs, dict) or str(prefs.get('device_id')).lower() != target[0]:
                continue
            if prefs.get('error') is not None:
                raise RuntimeError('NTPods could not load the saved assignments. Check them in the app.')
            current = _pair_from(prefs.get('records'))
            if desired is None:
                desired = left or current[0], right or current[1]
                if desired == current:
                    return current
                send({'cmd': 'companion_set_preference', 'key': KEY, 'device_id': target[0],
                      'value': MAPPINGS[desired], 'request_id': request_id})
            elif receipt:
                if desired != current:
                    raise RuntimeError('NTPods returned a different assignment. Read it again.')
                return current
    raise RuntimeError('No confirmed NTPods response. Check that the matching preview is running.')


def _events(stream):
    import msvcrt
    import _winapi
    handle = msvcrt.get_osfhandle(stream.fileno())
    end = time.monotonic() + 5
    pending = bytearray()
    while time.monotonic() < end:
        available, _ = _winapi.PeekNamedPipe(handle, 0)
        if not available:
            time.sleep(.02)
            continue
        block = stream.read(min(65536, available))
        if not block:
            break
        pending.extend(block)
        if len(pending) > 1024 * 1024:
            raise RuntimeError('Oversized NTPods event')
        while b'\n' in pending:
            line, _, pending = pending.partition(b'\n')
            try:
                obj = json.loads(line)
            except ValueError as exc:
                raise RuntimeError('Malformed NTPods event') from exc
            if isinstance(obj, dict):
                yield obj


PIPE = r'\\.\pipe\NTPodsDongle-'


def ntpods(serial, left, right):
    if sys.platform != 'win32':
        raise RuntimeError('Use stems --run with a left or right assignment on Linux')
    try:
        with open(PIPE + 'events', 'r+b', buffering=0) as events, open(PIPE + 'cmds', 'r+b', buffering=0) as commands:
            def send(message):
                line = json.dumps(message, separators=(',', ':')).encode() + b'\n'
                if commands.write(line) != len(line):
                    raise RuntimeError('Incomplete NTPods command. Check the assignments again.')
            return configure(_events(events), send, serial, left, right)
    except FileNotFoundError as exc:
        raise RuntimeError('Start NTPods to read or save assignments, or use stems --run without it') from exc



def require_standalone():
    if sys.platform == 'win32':
        try:
            with open(PIPE + 'cmds', 'r+b', buffering=0):
                raise RuntimeError('Close NTPods before --run, or omit --run to save assignments there')
        except FileNotFoundError:
            pass


WIRE = LAYOUTS['stem_shortcuts']['groups']['action']
STATUS = LAYOUTS['stem_shortcuts_status']
FLAGS = STATUS['groups']['flag']
MAX_AGE = STATUS['constants']['max_age_ms']
CA_ID, CA_VALUES = SETTINGS[CONVERSATION]


def exchange(client, action, session=0, owner=0, ack=0):
    request = struct.pack('<BBIII', FEATURES[KEY], WIRE[action], session, owner, ack)
    response = typed_request(client.device, request, client.generation)
    if len(response) != STATUS['size']:
        raise RuntimeError('Invalid stem status length')
    version, flags, event, bud, active, token, seq, age = struct.unpack('<4BIIIH', response)
    if version != STATUS['version'] or not active or (session and session != active):
        raise RuntimeError('The stem session changed')
    if action != 'renew':
        if flags & ~3 or token or event or bud or seq or age:
            raise RuntimeError('Unexpected private stem status')
    elif token != owner or not owner or flags not in (7, 15):
        raise RuntimeError('Invalid stem lease')
    press = None
    if event or bud or seq or age:
        if (flags != 15 or event != STATUS['groups']['event']['triple_press'] or
                bud not in (1, 2) or not seq or age >= MAX_AGE):
            raise RuntimeError('Malformed or expired triple press')
        press = (seq, bud)
    return active, flags, press


def _toggle_conversation(client, pending, guard):
    before = client.read().get(CA_ID)
    if not before or before[2] not in CA_VALUES.values():
        print('Waiting for a valid Conversation Awareness report. Press again once available.', file=sys.stderr)
        return None
    # Some models apply this silently. A new report revision supersedes a
    # local request. Never carry the request over a handoff or a lost lease.
    value = pending[1] if pending and pending[0] == before[1:] else before[2]
    target = CA_VALUES['off'] if value == CA_VALUES['on'] else CA_VALUES['on']
    guard()
    payload = struct.pack('<BBI', FEATURES['write_setting'], CA_ID, target)
    if typed_request(client.device, payload, client.generation):
        raise RuntimeError('Unexpected Conversation Awareness reply. Check before retrying.')
    print('Conversation Awareness requested', 'On' if target == CA_VALUES['on'] else 'Off')
    return before[1:], target


def listen(client, pair):
    session, flags, _ = exchange(client, 'probe')
    if not flags & FLAGS['supported']:
        raise RuntimeError('This pair does not support triple-press shortcuts')
    if not flags & FLAGS['eligible']:
        raise RuntimeError('Wait for PC audio control and close the microphone before starting')
    owner = secrets.randbits(32) or 1
    ack = 0
    pending = None
    hearing = None
    print(describe(pair))
    try:
        # Initial contention is an error. Never steal the other listener's lease.
        result = exchange(client, 'renew', session, owner)
        print('Listening until Ctrl+C. A phone takeover suspends both shortcuts.')
        while True:
            press = result[2]
            if press:
                seq, bud = press
                if ack and not 0 < ((seq - ack) & 0xffffffff) < 0x80000000:
                    raise RuntimeError('Out-of-order triple press')
                action = pair[bud - 1]

                def guard():
                    if exchange(client, 'renew', session, owner)[2] != press:
                        raise RuntimeError('The triple press is no longer current')

                try:
                    if action == PREVIOUS:
                        exchange(client, 'previous', session, owner, seq)
                    elif action == HEARING:
                        if hearing is None:
                            hearing = HearingSettings(client.device, client.generation)
                        hearing.set('hearing-aid', None, stem_guard=guard)
                        print('Hearing Aid change confirmed')
                    elif action == CONVERSATION:
                        pending = _toggle_conversation(client, pending, guard)
                    else:
                        raise RuntimeError('Unsupported triple press')
                except (HearingReportsPending, RequestRejected) as error:
                    # A takeover can reject the final pre-write check. Retire
                    # this press and let the next renewal check the lease.
                    if isinstance(error, RequestRejected) and error.code != 2:
                        raise
                    print(error, file=sys.stderr)
                # The last sequence is also a fence. A renewal carrying it
                # cannot silently acquire a new lease after a short handoff.
                ack = seq
            time.sleep(.25)
            try:
                result = exchange(client, 'renew', session, owner, ack)
            except RequestRejected as error:
                if error.code != 2:
                    raise
                # No action is retried. Wait for a positive route on the same
                # session, then acquire with a fresh owner and no old ACK.
                pending = None
                while not exchange(client, 'probe', session)[1] & FLAGS['eligible']:
                    time.sleep(.5)
                owner = secrets.randbits(32) or 1
                ack = 0
                result = exchange(client, 'renew', session, owner)
    finally:
        try:
            exchange(client, 'stop', session, owner)
        except (OSError, RuntimeError) as error:
            print(f'Could not confirm Stop ({error}). The dongle lease expires in three seconds.', file=sys.stderr)
