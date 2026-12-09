"""Install the official AirPods Pro 3 earbud update through the USB dongle."""
from contextlib import contextmanager, suppress
import hashlib
import os
from pathlib import Path
import time

import airpods_catalog
from airpods_uarp import UarpSession
from airpods_update_usb import UpdateTransport, identify, wait_reconnect


BUDS = ('A3063', 'A3064')


@contextmanager
def _session(device, target, *, bulk=False):
    transport = UpdateTransport(device, target, bulk=bulk)
    transport.open()
    try:
        yield UarpSession(transport)
    except BaseException:
        with suppress(RuntimeError, OSError):
            transport.close()
        raise
    else:
        transport.close()


def _show_components(components, build):
    verified = True
    for model in BUDS:
        component = components.get(model)
        active = component.active if component else None
        staged = component.staged if component else None
        verified &= active == build
        print(f'{model} active {active or "unknown"}, staged {staged or "unknown"}')
    case = components.get('A3122')
    if case and case.active:
        print(f'Charging case active {case.active}')
    return verified


def _journal(target, build):
    # Keep a local hash of the selected dongle and bond, plus Apply intents.
    root = Path(os.environ.get('LOCALAPPDATA') or Path.home() / 'AppData' / 'Local')
    key = hashlib.sha256(target.serial.upper().encode('ascii') + b'\0' + target.peer).hexdigest()
    return root / 'AirPodsDongle' / 'update-attempts' / key / build


def _mark_apply(journal, model):
    if model not in BUDS:
        raise RuntimeError('Update attempted to apply to an unexpected component')
    journal.mkdir(parents=True, exist_ok=True)
    try:
        with (journal / model).open('xb') as marker:
            marker.write(b'apply requested\n')
            marker.flush()
            os.fsync(marker.fileno())
    except FileExistsError as error:
        raise RuntimeError(f'{model} already has an Apply attempt. Read the active firmware before retrying.') from error


def _versions_for_install(components, build):
    expected = airpods_catalog.release_order(build)
    for model in BUDS:
        component = components.get(model)
        try:
            installed = airpods_catalog.release_order(component.active if component else None)
        except ValueError as error:
            raise RuntimeError(f'{model} must report its active public build before an update') from error
        if installed > expected:
            raise RuntimeError(f'{model} already has a newer build than {build}')


def verify(device, build):
    try:
        airpods_catalog.release_order(build)
    except ValueError as error:
        raise RuntimeError('Enter an Apple public firmware build such as 9B47') from error
    target = identify(device)
    with _session(device, target) as session:
        components = session.verify(build)
    return _show_components(components, build)


def _secondary_readback(device, target, applied, build, deadline):
    # A downstream bud can reboot without closing the primary's AACP channel.
    while (remaining := deadline - time.monotonic()) > 0:
        try:
            with _session(device, target) as session:
                components = session.verify(build, timeout=min(15, remaining))
        except (RuntimeError, OSError):
            try:
                if identify(device) != target:
                    return None
            except (RuntimeError, OSError):
                return None
        else:
            if (all(model in components and components[model].active for model in BUDS)
                    and all(components[model].active == build for model in applied)):
                return components
        time.sleep(min(2, max(0, deadline - time.monotonic())))
    return None


def install(device):
    target = identify(device)
    asset = airpods_catalog.latest_asset(airpods_catalog.fetch_catalog())
    build = asset.build
    with _session(device, target) as session:
        components = session.discover()
    _versions_for_install(components, build)
    if _show_components(components, build):
        return True

    journal = _journal(target, build)
    attempted = frozenset(model for model in BUDS if (journal / model).exists())
    if all(components[model].active == build or model in attempted for model in BUDS):
        return False
    print(f'Verifying Apple package {build}. Keep both earbuds close to the dongle.', flush=True)
    with airpods_catalog.verified_firmware(asset) as image:
        deadline = time.monotonic() + 60 * 60
        owned_device = None
        try:
            for _ in BUDS:
                attempted = frozenset(model for model in BUDS if (journal / model).exists())
                pending = [model for model in BUDS if components[model].active != build]
                remaining = deadline - time.monotonic()
                if remaining <= 0 or all(model in attempted for model in pending):
                    return False
                image.seek(0)
                with _session(owned_device or device, target, bulk=True) as session:
                    transfer = session.install(image, build, attempted_models=attempted,
                                               before_apply=lambda model: _mark_apply(journal, model), timeout_s=remaining)
                applied = [model for model in pending if model not in attempted and (journal / model).exists()]
                if not applied:
                    return False
                read_deadline = min(deadline, time.monotonic() + 300)
                if any(model in transfer and transfer[model].route != 0 for model in applied):
                    print('Reading both active versions as the secondary earbud returns.', flush=True)
                    current = _secondary_readback(owned_device or device, target, applied, build, read_deadline)
                    if current is not None:
                        if _show_components(current, build):
                            return True
                        _versions_for_install(current, build)
                        components = current
                        continue
                remaining = read_deadline - time.monotonic()
                if remaining <= 0:
                    return False
                print('Waiting for the selected AirPods to reconnect. Then reading both active versions.', flush=True)
                if owned_device is not None:
                    owned_device.close()
                    owned_device = None
                try:
                    owned_device, target = wait_reconnect(target, timeout_s=remaining)
                except TimeoutError:
                    return False
                with _session(owned_device, target) as session:
                    components = session.verify(build)
                if _show_components(components, build):
                    return True
                if any(model not in components or not components[model].active for model in BUDS):
                    return False
                _versions_for_install(components, build)
        finally:
            if owned_device is not None:
                owned_device.close()
    return False
