#!/usr/bin/env python3
"""Read-only Pico audio diagnostics over Windows HID or Android/Linux hidraw.

No companion app is needed. Run on Android with root and a Python installation.
Output is JSON Lines; use --output to retain a bounded capture locally.
"""
import argparse
from contextlib import contextmanager, nullcontext
import ctypes as C
import glob
import json
import os
import struct
import sys
import time

HEADER = b'APDG' + bytes((1, 64))
USB_VENDOR = 0xcafe
USB_PRODUCTS = (0x4015, 0x4005)  # Audio composite or control-only mode.
RPC_ADMISSION_SECONDS = 2


class Hid:
    def __init__(self, serial=None):
        self.handle = None
        if os.name != 'nt':
            import fcntl
            self.ioctl = fcntl.ioctl
            found = []
            for path in glob.glob('/dev/hidraw*'):
                fd, keep = None, False
                try:
                    fd = os.open(path, os.O_RDWR | os.O_CLOEXEC)
                    info = bytearray(8)
                    self.ioctl(fd, 0x80084803, info, True)
                    _, vid, pid = struct.unpack('<IHH', info)
                    if vid != USB_VENDOR or pid not in USB_PRODUCTS:
                        continue
                    unique = bytearray(256)
                    try:
                        self.ioctl(fd, 0x81004808, unique, True)  # HIDIOCGRAWUNIQ(256)
                        identity = unique.split(b'\0', 1)[0].decode('utf-8')
                    except (OSError, UnicodeDecodeError):
                        identity = None
                    if serial and identity != serial:
                        continue
                    # Older firmware also exposes a separate motion interface.
                    status = bytearray(64)
                    status[0] = 2
                    if self.ioctl(fd, 0xC0404807, status, True) != 64 or status[:7] != b'\x02' + HEADER:
                        continue
                    found.append((fd, identity))
                    keep = True
                except OSError:
                    continue
                finally:
                    if fd is not None and not keep:
                        os.close(fd)
            if len(found) != 1:
                for fd, _ in found:
                    os.close(fd)
                raise RuntimeError('Expected exactly one matching Pico HID interface (CAFE:4015/4005)')
            self.handle, self.serial = found[0]
            return
        from ctypes import wintypes as W
        self.kernel = C.WinDLL('kernel32', use_last_error=True)
        self.hid = C.WinDLL('hid', use_last_error=True)
        setup = C.WinDLL('setupapi', use_last_error=True)

        class Guid(C.Structure):
            _fields_ = [('a', W.DWORD), ('b', W.WORD), ('c', W.WORD), ('d', C.c_ubyte * 8)]

        class Interface(C.Structure):
            _fields_ = [('size', W.DWORD), ('guid', Guid), ('flags', W.DWORD), ('reserved', C.c_void_p)]

        class Attributes(C.Structure):
            _fields_ = [('size', W.DWORD), ('vid', W.WORD), ('pid', W.WORD), ('version', W.WORD)]

        class Overlapped(C.Structure):
            _fields_ = [('internal', C.c_size_t), ('internal_high', C.c_size_t),
                        ('offset', W.DWORD), ('offset_high', W.DWORD), ('event', W.HANDLE)]

        self.Overlapped = Overlapped
        self.kernel.CreateEventW.restype = W.HANDLE
        self.kernel.CreateEventW.argtypes = [C.c_void_p, W.BOOL, W.BOOL, W.LPCWSTR]
        self.kernel.WaitForSingleObject.argtypes = [W.HANDLE, W.DWORD]
        self.kernel.WaitForSingleObject.restype = W.DWORD
        self.kernel.CreateMutexW.argtypes = [C.c_void_p, W.BOOL, W.LPCWSTR]
        self.kernel.CreateMutexW.restype = W.HANDLE
        self.kernel.ReleaseMutex.argtypes = [W.HANDLE]
        self.kernel.DeviceIoControl.argtypes = [W.HANDLE, W.DWORD, C.c_void_p, W.DWORD,
                                               C.c_void_p, W.DWORD, C.POINTER(W.DWORD), C.POINTER(Overlapped)]
        self.kernel.CancelIoEx.argtypes = [W.HANDLE, C.POINTER(Overlapped)]
        self.kernel.GetOverlappedResult.argtypes = [W.HANDLE, C.POINTER(Overlapped), C.POINTER(W.DWORD), W.BOOL]

        setup.SetupDiGetClassDevsW.restype = W.HANDLE
        setup.SetupDiGetClassDevsW.argtypes = [C.POINTER(Guid), W.LPCWSTR, W.HWND, W.DWORD]
        setup.SetupDiEnumDeviceInterfaces.argtypes = [W.HANDLE, C.c_void_p, C.POINTER(Guid), W.DWORD, C.POINTER(Interface)]
        setup.SetupDiGetDeviceInterfaceDetailW.argtypes = [W.HANDLE, C.POINTER(Interface), C.c_void_p, W.DWORD, C.POINTER(W.DWORD), C.c_void_p]
        setup.SetupDiDestroyDeviceInfoList.argtypes = [W.HANDLE]
        self.kernel.CreateFileW.restype = W.HANDLE
        self.kernel.CreateFileW.argtypes = [W.LPCWSTR, W.DWORD, W.DWORD, C.c_void_p, W.DWORD, W.DWORD, W.HANDLE]
        self.kernel.CloseHandle.argtypes = [W.HANDLE]
        self.hid.HidD_GetAttributes.argtypes = [W.HANDLE, C.POINTER(Attributes)]
        self.hid.HidD_GetPreparsedData.argtypes = [W.HANDLE, C.POINTER(C.c_void_p)]
        self.hid.HidD_FreePreparsedData.argtypes = [C.c_void_p]
        self.hid.HidP_GetCaps.argtypes = [C.c_void_p, C.c_void_p]
        self.hid.HidD_GetSerialNumberString.argtypes = [W.HANDLE, C.c_void_p, W.DWORD]
        for name in ('HidD_GetFeature', 'HidD_SetFeature'):
            getattr(self.hid, name).argtypes = [W.HANDLE, C.c_void_p, W.DWORD]
        guid = Guid()
        self.hid.HidD_GetHidGuid(C.byref(guid))
        info = setup.SetupDiGetClassDevsW(C.byref(guid), None, None, 0x12)
        if info == C.c_void_p(-1).value:
            raise C.WinError(C.get_last_error())
        found = []
        try:
            for index in range(256):
                interface = Interface()
                interface.size = C.sizeof(interface)
                if not setup.SetupDiEnumDeviceInterfaces(info, None, C.byref(guid), index, C.byref(interface)):
                    if C.get_last_error() == 259:
                        break
                    raise C.WinError(C.get_last_error())
                required = W.DWORD()
                setup.SetupDiGetDeviceInterfaceDetailW(info, C.byref(interface), None, 0, C.byref(required), None)
                if not 8 <= required.value <= 65536:
                    raise RuntimeError('Invalid HID interface detail size')
                detail = C.create_string_buffer(required.value)
                struct.pack_into('<I', detail, 0, 8 if C.sizeof(C.c_void_p) == 8 else 6)
                if not setup.SetupDiGetDeviceInterfaceDetailW(info, C.byref(interface), detail, required, None, None):
                    raise C.WinError(C.get_last_error())
                path = C.wstring_at(C.addressof(detail) + 4)
                if not any(f'vid_cafe&pid_{pid:04x}' in path.lower() for pid in USB_PRODUCTS):
                    continue
                handle = self.kernel.CreateFileW(path, 0xc0000000, 3, None, 3, 0x40000000, None)
                if handle == C.c_void_p(-1).value:
                    raise C.WinError(C.get_last_error())
                keep = False
                try:
                    attr = Attributes()
                    attr.size = C.sizeof(attr)
                    if (not self.hid.HidD_GetAttributes(handle, C.byref(attr)) or
                        attr.vid != USB_VENDOR or attr.pid not in USB_PRODUCTS):
                        continue
                    prep = C.c_void_p()
                    if not self.hid.HidD_GetPreparsedData(handle, C.byref(prep)):
                        raise C.WinError(C.get_last_error())
                    caps = C.create_string_buffer(64)
                    try:
                        status = self.hid.HidP_GetCaps(prep, caps)
                    finally:
                        self.hid.HidD_FreePreparsedData(prep)
                    if status != 0x110000 or struct.unpack_from('<HH', caps) != (1, 0xff31) or struct.unpack_from('<H', caps, 8)[0] != 64:
                        continue
                    value = C.create_unicode_buffer(256)
                    if not self.hid.HidD_GetSerialNumberString(handle, value, C.sizeof(value)):
                        raise C.WinError(C.get_last_error())
                    if serial and value.value != serial:
                        continue
                    found.append((handle, value.value))
                    keep = True
                finally:
                    if not keep:
                        self.kernel.CloseHandle(handle)
        finally:
            setup.SetupDiDestroyDeviceInfoList(info)
        if len(found) != 1:
            for handle, _ in found:
                self.kernel.CloseHandle(handle)
            raise RuntimeError('Expected exactly one matching Pico vendor HID collection')
        self.handle, self.serial = found[0]

    @contextmanager
    def transaction(self):
        # Both writing reports share this host lock. Each has one receipt per dongle.
        if os.name == 'nt':
            mutex = self.kernel.CreateMutexW(None, False, 'Local\\NTPods.DongleRpc.' + self.serial.upper())
            if not mutex:
                raise C.WinError(C.get_last_error())
            try:
                result = self.kernel.WaitForSingleObject(mutex, RPC_ADMISSION_SECONDS * 1000)
                if result == 258:  # WAIT_TIMEOUT
                    raise RequestRejected(2, 'waiting for the host transaction lock')
                if result not in (0, 0x80):  # WAIT_OBJECT_0 or WAIT_ABANDONED, both grant ownership.
                    raise C.WinError(C.get_last_error())
                try:
                    yield
                finally:
                    self.kernel.ReleaseMutex(mutex)
            finally:
                self.kernel.CloseHandle(mutex)
        else:
            import fcntl
            deadline = time.monotonic() + RPC_ADMISSION_SECONDS
            while True:
                try:
                    fcntl.flock(self.handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    break
                except BlockingIOError:
                    if time.monotonic() >= deadline:
                        raise RequestRejected(2, 'waiting for the host transaction lock') from None
                    time.sleep(.01)
            try:
                yield
            finally:
                fcntl.flock(self.handle, fcntl.LOCK_UN)

    def close(self):
        if self.handle is not None:
            if os.name == 'nt':
                self.kernel.CloseHandle(self.handle)
            else:
                os.close(self.handle)
            self.handle = None

    def get(self, report):
        data = bytearray(64)
        data[0] = report
        if os.name == 'nt':
            self._feature(False, data)
        else:
            self.ioctl(self.handle, 0xC0404807, data, True)
        if data[:7] != bytes((report,)) + HEADER:
            raise RuntimeError('Unsupported HID report identity/version')
        return data

    def set(self, data):
        if os.name == 'nt':
            self._feature(True, data)
        else:
            self.ioctl(self.handle, 0xC0404806, data)

    def _feature(self, writing, data):
        from ctypes import wintypes as W
        event = self.kernel.CreateEventW(None, True, False, None)
        if not event:
            raise C.WinError(C.get_last_error())
        transfer = self.Overlapped()
        transfer.event = event
        count = W.DWORD()
        buffer = (C.c_ubyte * 64).from_buffer(data)
        try:
            ok = self.kernel.DeviceIoControl(self.handle, 0x000b0191 if writing else 0x000b0192,
                                            buffer if writing else None, 64 if writing else 0,
                                            None if writing else buffer, 0 if writing else 64,
                                            C.byref(count), C.byref(transfer))
            if not ok and C.get_last_error() != 997:
                raise C.WinError(C.get_last_error())
            if not ok and self.kernel.WaitForSingleObject(event, 400) != 0:
                self.kernel.CancelIoEx(self.handle, C.byref(transfer))
                # The kernel owns buffer/OVERLAPPED until cancellation completes.
                self.kernel.GetOverlappedResult(self.handle, C.byref(transfer), C.byref(count), True)
                raise TimeoutError('USB feature transfer exceeded 400 ms')
            if not self.kernel.GetOverlappedResult(self.handle, C.byref(transfer), C.byref(count), False):
                raise C.WinError(C.get_last_error())
            if not writing and count.value != 64:
                raise RuntimeError('Incomplete USB feature report')
        finally:
            self.kernel.CloseHandle(event)


class Unsupported(RuntimeError):
    pass


class SessionChanged(RuntimeError):
    """The dongle changed transport generation during an RPC."""


class RequestRejected(RuntimeError):
    def __init__(self, code, stage=None):
        self.code = code
        message = {1: 'malformed request', 2: 'control channel busy',
                   3: 'stale session', 4: 'AirPods disconnected', 5: 'device timeout',
                   6: 'transport failure', 8: 'cancelled'}.get(code, str(code))
        super().__init__('RPC failure: ' + message + (f' ({stage})' if stage else ''))


TRACE_STATS = ('usb_packets', 'usb_frames', 'usb_gap_max_us', 'usb_bad_packets',
               'usb_short_reads', 'startup_dropped_frames', 'active_dropped_frames',
               'startup_zero_frames', 'active_zero_frames', 'timer_late_max_us',
               'encode_max_us', 'send_wait_max_us', 'send_gap_max_us', 'packet_age_max_us',
               'controller_flushes', 'controller_completed_packets', 'discarded_debt_frames',
               'timeline_recoveries', 'pcm_min', 'pcm_max', 'clock_rate_q16',
               'ble_scan_requested', 'usb_alternate_setting', 'encode_unit_max_us')
TRACE_EVENTS = {1: 'drop', 2: 'zero_fill', 3: 'timer_late', 4: 'send_wait',
                5: 'timeline_recovery', 6: 'controller_flush', 7: 'usb_error',
                8: 'format', 9: 'game', 10: 'airpods_credit_gap', 11: 'usb_eld_gap',
                12: 'usb_rtp_skip', 13: 'usb_duplex_catchup', 14: 'usb_phase_deficit',
                15: 'usb_zero_restore_restart', 16: 'usb_refill', 17: 'usb_rtp_restart',
                18: 'buffer_write', 19: 'delay_report', 20: 'usb_cancelled_grant',
                21: 'usb_grant_poll', 22: 'usb_drain_finish', 23: 'usb_drain_stop',
                24: 'usb_recovery_stage', 25: 'usb_radio_queue', 26: 'usb_stream_repair',
                27: 'encoder_discard', 28: 'usb_radio_bus'}
USB_RESTART_STAGES = ('begin', 'suspend_accepted', 'encoder_reset', 'request_start',
                      'start_accepted', 'program_submitted', 'start_dispatch_observed',
                      'packet_buffer_free_observed')
USB_REPAIR_STAGES = ('trim', 'remeasure', 'complete', 'fallback', 'cancel')


def decode_trace(data):
    if len(data) != 512 or data[0:2] != b'\x01\x10' or data[2] > 24:
        raise RuntimeError('Unsupported audio trace layout')
    if data[3] & 1 and data[2] > 23:
        raise RuntimeError('Recovery snapshot overlaps event history')
    if data[3] & 2 and (not data[3] & 1 or data[2] > 21):
        raise RuntimeError('Invalid automatic restart history')
    result = dict(zip(('time_us_wrapped', 'event_serial', 'pcm_used', 'sample_debt',
                       'game_phase', 'rtp_timestamp', 'reserved'), struct.unpack_from('<7I', data, 4)))
    result['usb_timeline_recovery'] = None
    if data[28] & 0x80:
        reasons = ('usb_pcm_drop', 'deadline_debt', 'stale_send')
        result['usb_timeline_recovery'] = {
            'last_reasons': [reason for bit, reason in enumerate(reasons) if data[28] & (1 << bit)],
            'counts_mod_256': dict(zip(reasons, data[29:32])),
        }
        if data[3] & 1:
            decision = None
            if data[28] & 7:
                us, pcm, debt, lost, credit, submit, packet, state, game = struct.unpack_from('<I4H4B', data, 496)
                decision = dict(time_us_wrapped=us, retained_pcm_frames=pcm, due_frames=debt,
                                already_dropped_frames=lost, trim_credit_frames=credit,
                                last_accepted_submit_age_ms=None if submit == 255 else submit,
                                queued_packet_age_ms=None if packet == 255 else packet,
                                packet_state={0: 'empty', 1: 'prepared', 2: 'waiting_for_grant',
                                              3: 'waiting_to_retry'}.get(state, state),
                                game_phase=game & 0x3f, game_requested=bool(game & 0x40),
                                adjusting=bool(game & 0x80))
            result['usb_timeline_recovery']['decision'] = decision
    if data[3] & 2:
        stages = {}
        for i, stage in enumerate(USB_RESTART_STAGES[1:]):
            elapsed, flushes = struct.unpack_from('<HH', data, 468 + 4*i)
            if elapsed != 0xffff:
                stages[stage] = dict(elapsed_ms=elapsed, controller_flushes=flushes)
        result['usb_automatic_restart'] = dict(time_us_wrapped=struct.unpack_from('<I', data, 464)[0],
                                               stages=stages)
    result['stats'] = dict(zip(TRACE_STATS, struct.unpack_from('<24I', data, 32)))
    result['events'] = _decode_events(data, 128)
    return result


def decode_incident(data):
    if (len(data) < 8 or data[:2] != b'\x01\x10' or data[2] > 10 or data[3] != 0
            or len(data) != 8 + data[2]*16):
        raise RuntimeError('Unsupported USB incident history')
    return dict(incident_serial=struct.unpack_from('<I', data, 4)[0], events=_decode_events(data, 8))


def decode_radio_study(data):
    """Counters cover the interval from the preceding credit, including time before the trigger."""
    if (len(data) < 8 or data[:2] != bytes((1, 64)) or data[2] > 7 or data[3] > 1
            or len(data) != 8 + data[2]*64):
        raise RuntimeError('Unsupported radio study history')
    fields = ('wait_ms_at_trigger', 'tx_backlog_bytes_at_trigger', 'rx_backlog_bytes_at_trigger',
              'tx_peak_bytes', 'rx_peak_bytes', 'tx_consumed_bytes', 'polls', 'empty_reads',
              'airpods_rx_acl', 'other_rx', 'tx_airpods_acl', 'first_returned_slots', 'flushes',
              'mode_interval_slots', 'tx_backlog_bytes_at_return', 'rx_errors')
    records = []
    for offset in range(8, len(data), 64):
        trigger, epoch, credit, returned, poll_gap, poll_age = struct.unpack_from('<6I', data, offset)
        counters = dict(zip(fields, struct.unpack_from('<16H', data, offset + 24)))
        for key in ('tx_backlog_bytes_at_trigger', 'rx_backlog_bytes_at_trigger', 'tx_backlog_bytes_at_return'):
            if counters[key] == 0xffff:
                counters[key] = None
        flags, free, limit, outstanding, scan, priority, mode, role = data[offset+56:offset+64]
        if flags & 0x80 or any(value not in (0, 1, 255) for value in (scan, priority, role)):
            raise RuntimeError('Unsupported radio study record')
        # A wrapped timestamp of zero is valid. Only the flags distinguish missing samples.
        has_credit, has_return = bool(flags & 1), bool(flags & 2)
        records.append(dict(
            trigger_us_wrapped=trigger, link_epoch=epoch,
            last_credit_us_wrapped=credit if has_credit else None,
            first_return_us_wrapped=returned if has_return else None,
            credit_age_us_at_trigger=(trigger-credit) & 0xffffffff if has_credit else None,
            trigger_to_return_us=(returned-trigger) & 0xffffffff if has_return else None,
            credit_gap_us=(returned-credit) & 0xffffffff if has_credit and has_return else None,
            max_poll_gap_us=poll_gap, last_poll_age_us_at_trigger=None if poll_age == 0xffffffff else poll_age,
            last_credit_valid=has_credit, returned=has_return, closed_before_return=bool(flags & 4),
            mic=bool(flags & 8), game=bool(flags & 16), packet_buffer_reserved=bool(flags & 32),
            invalid_index_observed=bool(flags & 64), free_acl_slots=free, effective_acl_limit=limit,
            airpods_outstanding_acl_packets=outstanding, scan_confirmed=None if scan == 255 else bool(scan),
            priority=None if priority == 255 else ('ordinary', 'high')[priority],
            mode=None if mode == 255 else mode, role=None if role == 255 else ('central', 'peripheral')[role],
            **counters))
    return dict(radio_study_serial=struct.unpack_from('<I', data, 4)[0],
                variant=('ordinary', 'test_priority')[data[3]], records=records)


def _decode_events(data, offset):
    events = []
    for i in range(data[2]):
        us, kind, a, b = struct.unpack_from('<4I', data, offset + 16*i)
        event = dict(time_us_wrapped=us, kind=TRACE_EVENTS.get(kind, kind), a=a, b=b)
        if kind == 10:
            event.update(gap_ms=a, completed_acl_packets=b)
        elif kind == 11:
            event.update(send_gap_us=a, rtp_timestamp=b)
        elif kind == 12:
            event.update(skipped_rtp_numbers=a, rtp_timestamp=b)
        elif kind == 13:
            event.update(already_dropped_usb_frames=a, pre_catchup_debt_frames=b)
        elif kind in (14, 15):
            event.update(accepted_audio_deficit_us=a, over_budget_us=b)
        elif kind == 16:
            event.update(goal_frames=a & 0xffff, gained_frames=b if b < 2**31 else b - 2**32,
                         stop={0: 'complete', 1: 'reserve', 2: 'deferred', 3: 'failed',
                               4: 'cancelled'}.get(a >> 16, 'unknown'))
        elif kind == 17:
            event.update(previous_timestamp=a, previous_au=b)
        elif kind == 18:
            event.update(target_ms=a, previous_report_revision=b)
        elif kind == 19:
            event.update(pending_target_ms=a or None, delay_tenths_ms=b)
        elif kind == 20:
            event.update(grant_wait_ms=a, transport_budget_ms=b)
        elif kind == 21:
            event.update(last_submit_age_us=a, queued_packet_age_us=b)
        elif kind in (22, 23):
            event.update(drain_elapsed_ms=a, submit_delta_from_drain_grant_us=None if b == 0xffffffff else b)
        elif kind == 24:
            event.update(stage=USB_RESTART_STAGES[a] if a < len(USB_RESTART_STAGES) else a,
                         recovery_elapsed_ms=b)
        elif kind == 25:
            event.update(free_acl_slots=a & 0xff, effective_acl_limit=(a >> 8) & 0xff,
                         airpods_outstanding_acl_packets=(a >> 16) & 0xff,
                         packet_buffer_reserved=bool(a & (1 << 24)),
                         last_completion_age_ms=None if b == 0xffffffff else b)
        elif kind == 26:
            event['stage'] = USB_REPAIR_STAGES[a] if a < len(USB_REPAIR_STAGES) else a
            if a == 0:
                event['skipped_source_frames'] = b
            elif a < len(USB_REPAIR_STAGES):
                event['repair_elapsed_ms'] = b
        elif kind == 27:
            event.update(discarded_frames=a, unsent_bytes=b)
        elif kind == 28:
            pending = bool(a & (1 << 30))
            event.update(transport_blocked_mod_65536=a & 0xffff, bus_pending=pending,
                         bus_pending_age_ms=(a >> 16) & 0x3fff if pending else None,
                         first_returning_grant=bool(a & (1 << 31)),
                         bus_committed_mod_65536=b & 0xffff, airpods_flushes_mod_65536=b >> 16)
        events.append(event)
    return events


def decode_late_packet(data):
    if len(data) != 76 or data[0] != 1 or data[1] > 2:
        raise RuntimeError('Unsupported late-packet snapshot')
    state = ('idle', 'armed', 'captured')[data[1]]
    if state != 'captured':
        return {'state': state}
    bus = data[52]
    if bus not in (0, 1, 3) or data[64] > 2:
        raise RuntimeError('Invalid late-packet flags')
    names = ('previous_submission', 'prepare', 'encode_start', 'encode_finish',
             'first_send_request', 'successful_send_entry', 'successful_submission')
    times = dict(zip(names, struct.unpack_from('<7I', data, 12)))
    times['bus_accepted'] = struct.unpack_from('<I', data, 56)[0] if bus & 1 else None
    times['bus_committed'] = struct.unpack_from('<I', data, 60)[0] if bus & 2 else None
    work_start, work_us = struct.unpack_from('<II', data, 68)
    ingress, debt, occupancy = struct.unpack_from('<III', data, 40)
    return dict(state=state, game_phase=data[2], adjusting=bool(data[3]), local_seid=data[6],
                avdtp_cid=struct.unpack_from('<H', data, 4)[0], rtp_timestamp=struct.unpack_from('<I', data, 8)[0],
                send_gap_us=(times['successful_submission'] - times['previous_submission']) & 0xFFFFFFFF,
                time_us_wrapped=times, usb_ingress_frames=ingress, debt_at_prepare_frames=debt,
                pcm_at_prepare_frames=occupancy, longest_work=('none', 'control', 'cdc')[data[64]],
                longest_work_start_us=work_start if data[64] else None, longest_work_us=work_us)


def connection_generation(device):
    return struct.unpack_from('<I', device.get(2), 8)[0]


def _transaction(device, payload, generation=None):
    read = (len(payload) == 1 and payload[0] in (5, 9, 11, 13, 15, 19)) or payload in (
        b'\x0b\x01', b'\x0b\x02', b'\x0b\x04', b'\x0b\x05')
    profile = len(payload) == 2 and payload[0] in (4, 12, 14, 18) and payload[1] in (0, 1)
    if not (read or profile):
        raise ValueError('Only diagnostic reads and explicit audio profiling controls are allowed')
    response = typed_request(device, payload, generation)
    if read and not response:
        raise RuntimeError('Invalid diagnostic length')
    return response


def typed_request(device, payload, generation=None):
    """One bounded report-3 typed request; never retries uncertain writes."""
    if not 1 <= len(payload) <= 42:
        raise ValueError('Typed requests must fit one 1..42 byte HID fragment')
    return rpc_request(device, payload, generation)


def rpc_request(device, payload, generation=None, operation=7):
    """One settings RPC, including fragmented ATT/AACP; commit exactly once."""
    if operation not in (1, 2, 3, 7) or not 1 <= len(payload) <= 512:
        raise ValueError('Invalid settings RPC operation or payload length')
    current = connection_generation(device)
    if generation is not None and generation != current:
        raise SessionChanged('Pico session changed; reconnect before issuing another command')
    with getattr(device, 'transaction', nullcontext)():
        return _rpc_locked(device, payload, current, operation)


def _rpc_locked(device, payload, generation, operation):
    # Older companions do not take the host lock. Let their request and response pages finish.
    deadline = time.monotonic() + RPC_ADMISSION_SECONDS
    first_page = None
    page_changed = False
    while True:
        if connection_generation(device) != generation:
            raise SessionChanged('Pico session changed before request')
        initial = device.get(3)
        if struct.unpack_from('<I', initial, 8)[0] != generation:
            raise SessionChanged('Pico session changed before request')
        phase = initial[21]
        total, offset = struct.unpack_from('<HH', initial, 16)
        partial = phase == 3 and offset + initial[20] < total
        if phase not in (1, 2) and not partial:
            break
        if first_page is None:
            first_page = initial
        elif initial != first_page:
            page_changed = True
        if time.monotonic() >= deadline:
            # A crashed legacy reader can leave COMPLETE parked at an intermediate page forever.
            if partial and not page_changed:
                break
            raise RequestRejected(2, 'waiting for an earlier request before upload')
        time.sleep(.01)
    sequence = (struct.unpack_from('<I', initial, 12)[0] + 1) & 0xffffffff or 1

    def send(op, total=0, offset=0, payload=b''):
        if connection_generation(device) != generation:
            raise SessionChanged('Pico session changed during request')
        data = bytearray(64)
        data[:7] = bytes((3,)) + HEADER
        data[7] = op
        struct.pack_into('<IIHHB', data, 8, generation, sequence, total, offset, len(payload))
        data[22:22 + len(payload)] = payload
        device.set(data)

    def wait(phase, offset):
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            if connection_generation(device) != generation:
                raise SessionChanged('Pico session changed during request')
            data = device.get(3)
            if data[7] == operation and struct.unpack_from('<II', data, 8) == (generation, sequence):
                if data[21] == 4:
                    if data[22] == 7:
                        raise Unsupported('Firmware does not support this request for this device')
                    raise RequestRejected(data[22], 'upload' if phase == 1 else 'response')
                if (data[21] == phase and struct.unpack_from('<H', data, 18)[0] == offset
                        and (phase != 1 or struct.unpack_from('<H', data, 16)[0] == len(payload))):
                    if data[20] > 42:
                        raise RuntimeError('Oversized HID page')
                    return data
            time.sleep(.005)
        raise TimeoutError('Pico diagnostic read timed out')

    for offset in range(0, len(payload), 42):
        fragment = payload[offset:offset + 42]
        send(operation, len(payload), offset, fragment)
        wait(1, offset + len(fragment))
    send(6)
    page = wait(3, 0)
    total = struct.unpack_from('<H', page, 16)[0]
    if not 0 <= total <= 4096:
        raise RuntimeError('Invalid diagnostic length')
    output = bytearray()
    while total:
        if struct.unpack_from('<H', page, 16)[0] != total or not page[20]:
            raise RuntimeError('Invalid diagnostic pagination')
        output.extend(page[22:22 + page[20]])
        if len(output) > total:
            raise RuntimeError('Diagnostic page exceeds declared length')
        if len(output) == total:
            break
        send(4, offset=len(output))
        page = wait(3, len(output))
    if connection_generation(device) != generation:
        raise SessionChanged('Pico session changed during read')
    return output


def feature(device, command, generation=None):
    if command not in (5, 9, 11, 13, 15, 19):
        raise ValueError('Collector permits audio/performance/trace reads only')
    return _transaction(device, bytes((command,)), generation)


def decode_inspect(data):
    if len(data)!=400 or data[0]!=1 or data[1]!=3 or data[2]>3 or not 1<=data[3]<=8:
        raise RuntimeError('Unsupported audio inspection layout')
    names=('usb_samples','usb_nonzero_samples','usb_peak_q15','usb_last_nonzero_us',
           'pcm_samples','pcm_nonzero_samples','pcm_peak_q15','pcm_last_nonzero_us',
           'submitted_au_count','submitted_au_us','submitted_au_bytes','encoder_generation',
           'submitted_au_sequence','usb_last_packet_us')
    result=dict(zip(names,struct.unpack_from('<14I',data,8)))
    if result['submitted_au_bytes']>2047 or bool(data[2]&1)!=(result['submitted_au_bytes']>320):
        raise RuntimeError('Invalid inspected AAC-ELD length')
    result.update(snapshot_us=struct.unpack_from('<I',data,4)[0],
                  rtp_timestamp=struct.unpack_from('<I',data,64)[0],
                  bad_eld_packets=struct.unpack_from('<I',data,76)[0],
                  truncated=bool(data[2]&1),active=bool(data[2]&2),asc_hex=data[68:68+data[3]].hex(),
                  au_hex=data[80:80+min(result['submitted_au_bytes'],320)].hex())
    return result


def decode_phone(data):
    if (len(data) not in (52, 64) or data[1] > 3 or
            (data[0], data[3], len(data)) not in ((1, 12, 52), (2, 15, 64))):
        raise RuntimeError('Unsupported phone diagnostic layout')
    names = ('packets', 'malformed', 'sequence_gaps', 'submit_failures',
             'decode_failures', 'buffer_resets', 'decoded_frames', 'last_packet_ms',
             'queued_packets', 'output_ready', 'last_decode_us', 'max_decode_us')
    if data[0] == 2:
        names += ('max_media_gap_ms', 'max_pcm_gap_ms', 'timestamp_discontinuities')
    result = dict(zip(names, struct.unpack_from('<' + str(data[3]) + 'I', data, 4)))
    if result['output_ready'] > 1:
        raise RuntimeError('Invalid phone output state')
    result.update(codec=data[1], flags=data[2])
    return result


def decode_radio(data):
    if (len(data) != 128 or data[:2] != bytes((1, 128)) or data[64] != 1 or
            data[2] & ~7 or data[3] & ~31 or data[14] & ~31 or data[15] & ~31 or
            data[65] & ~15 or data[66] > 6):
        raise RuntimeError('Unsupported radio/adaptation layout')
    valid = data[3]
    names = ('rssi', 'quality', 'tx_power', 'max_tx_power', 'afh_map')
    ages = struct.unpack_from('<5I', data, 32)
    measurements = dict(zip(names, (struct.unpack_from('<b', data, 16)[0], data[17],
        struct.unpack_from('<b', data, 18)[0], struct.unpack_from('<b', data, 19)[0],
        data[21:31].hex())))
    for index, name in enumerate(names):
        if not valid & (1 << index):
            measurements[name] = None
    adaptive_names = ('current_bps', 'ceiling_bps', 'target_bps', 'changes', 'errors',
        'last_change_ms', 'window_flush_events', 'window_pressure_events', 'window_elapsed_ms',
        'floor_bps', 'clean_ms', 'reserved', 'total_pressure_events', 'flush_events', 'radio_epoch')
    adaptive = dict(zip(adaptive_names, struct.unpack_from('<15I', data, 68)))
    del adaptive['reserved']
    adaptive.update(active=bool(data[65] & 1), frozen=bool(data[65] & 2),
        fault=bool(data[65] & 4), variable=bool(data[65] & 8),
        reason=('off', 'startup', 'clean', 'pressure', 'recover', 'frozen', 'fault')[data[66]])
    return dict(snapshot_ms=struct.unpack_from('<I', data, 4)[0],
        epoch=struct.unpack_from('<I', data, 8)[0], handle=struct.unpack_from('<H', data, 12)[0],
        connected=bool(data[2] & 1), sampling=bool(data[2] & 2), pending=bool(data[2] & 4),
        valid_mask=valid, failed_mask=data[14], unavailable_mask=data[15],
        rssi_relative_db=measurements['rssi'], quality=measurements['quality'],
        tx_power_dbm=measurements['tx_power'], max_tx_power_dbm=measurements['max_tx_power'],
        afh_mode=data[20] if valid & 16 else None, afh_map=measurements['afh_map'],
        age_ms={name: None if age == 0xffffffff else age for name, age in zip(names, ages)},
        flush_events=struct.unpack_from('<I', data, 52)[0],
        completed_packets=struct.unpack_from('<I', data, 56)[0], adaptive=adaptive)


def sample(device, trace=True, inspect=False, phone=False, radio=False, generation=None):
    if generation is None:
        generation = connection_generation(device)
    if radio:
        return dict(time=time.time(), radio=decode_radio(feature(device, 19, generation)))
    audio, perf = feature(device, 9, generation), feature(device, 5, generation)
    if len(audio) != 20 or len(perf) != 64 or audio[0] != 1 or perf[0] != 1:
        raise RuntimeError('Unsupported audio/performance layout')
    names = ('uptime_ms', 'pcm_used', 'pcm_capacity', 'pcm_peak', 'underflows', 'drops',
             'encoded_units', 'encode_us', 'encode_max_us', 'send_failures', 'recoveries',
             'heap_capacity', 'heap_allocated', 'heap_remaining', 'heap_arena')
    result = dict(time=time.time(), game_requested=bool(audio[12]), game_phase=audio[13],
                  audio_flags=audio[15], delay_tenths_ms=struct.unpack_from('<H', audio, 16)[0],
                  performance=dict(zip(names, struct.unpack_from('<15I', perf, 4))))
    for name in ('heap_allocated', 'heap_remaining', 'heap_arena'):
        if result['performance'][name] == 0xffffffff:
            result['performance'][name] = None
    if trace:
        try:
            result['trace'] = decode_trace(feature(device, 11, generation))
        except Unsupported:
            result['trace_supported'] = False
    if inspect:
        result['inspect']=decode_inspect(feature(device, 13, generation))
    if phone:
        try:
            result['phone']=decode_phone(feature(device, 15, generation))
        except Unsupported:
            result['phone_supported']=False
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seconds', type=int, help='Duration in seconds (default 60, one read for --incident or --radio-study)')
    parser.add_argument('--serial', help='Require this Pico serial on Windows')
    parser.add_argument('--output', help='JSONL destination (default stdout)')
    parser.add_argument('--legacy', action='store_true', help='Only existing feature 5/9 snapshots')
    parser.add_argument('--inspect', action='store_true', help='Include signal levels and the latest submitted AAC-ELD frame')
    parser.add_argument('--phone', action='store_true', help='Include phone input queue and decoder counters')
    parser.add_argument('--radio', action='store_true', help='Only cached radio and adaptive-bitrate readings, every two seconds')
    parser.add_argument('--late-packet', choices=('arm', 'read'),
                        help='Arm or read the first late single-unit USB AAC-ELD packet, then exit')
    parser.add_argument('--incident', action='store_true',
                        help='Read retained USB recovery and radio history only. Add --seconds to poll.')
    parser.add_argument('--radio-study', action='store_true',
                        help='Read retained controller credit and transport counters only. Add --seconds to poll.')
    args = parser.parse_args()
    history = args.incident or args.radio_study
    if args.seconds is None:
        args.seconds = 1 if history else 60
    if not 1 <= args.seconds <= 1800:
        parser.error('--seconds must be 1..1800')
    if args.legacy and (args.inspect or args.phone):
        parser.error('--legacy cannot be combined with --inspect or --phone')
    if args.radio and (args.legacy or args.inspect or args.phone):
        parser.error('--radio is a separate lightweight capture')
    if args.late_packet and (args.legacy or args.inspect or args.phone or args.radio):
        parser.error('--late-packet is a separate one-shot request')
    if history and (args.legacy or args.inspect or args.phone or args.radio or args.late_packet
                    or (args.incident and args.radio_study)):
        parser.error('--incident and --radio-study are separate read-only captures')
    output = open(args.output, 'x', encoding='utf-8') if args.output else sys.stdout
    device = Hid(args.serial)
    inspecting=False
    try:
        generation = connection_generation(device)
        if args.late_packet:
            selector = 2 if args.late_packet == 'arm' else 1
            print(json.dumps(decode_late_packet(_transaction(device, bytes((11, selector)), generation))), file=output)
            return
        if args.inspect:
            _transaction(device, bytes((14, 1)), generation);inspecting=True
        renewed=time.monotonic()
        end = time.monotonic() + args.seconds
        while time.monotonic() < end:
            started = time.monotonic()
            if inspecting and started-renewed>=10:
                _transaction(device, bytes((14, 1)), generation);renewed=started
            if history:
                selector, decode = (5, decode_radio_study) if args.radio_study else (4, decode_incident)
                reading = decode(_transaction(device, bytes((11, selector)), generation))
                reading['time'] = time.time()
            else:
                reading = sample(device, not args.legacy, args.inspect, args.phone, args.radio, generation)
            print(json.dumps(reading), file=output, flush=True)
            if history and args.seconds == 1:
                break
            time.sleep(max(0, (2 if args.radio else 1) - (time.monotonic() - started)))
    finally:
        if inspecting:
            try:
                _transaction(device, bytes((14, 0)), generation)
            except Exception as error:
                print('Inspection stop failed; firmware expires it after 120 seconds: '+str(error),file=sys.stderr)
        device.close()
        if output is not sys.stdout:
            output.close()


if __name__ == '__main__':
    main()
