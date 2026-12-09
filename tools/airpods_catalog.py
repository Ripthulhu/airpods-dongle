"""Read-only Apple public firmware catalog check for AirPods Pro 3."""
from dataclasses import dataclass
import base64
from contextlib import contextmanager
import hashlib
import http.client
import io
import re
import struct
import tempfile
import time
import xml.etree.ElementTree as ET
import zipfile


HOST = 'mesu.apple.com'
ASSET_TYPE = 'com.apple.MobileAsset.UARP.A3064'
FOLDER = ASSET_TYPE.replace('.', '_')
PATH = f'/assets/macos/{FOLDER}/{FOLDER}.xml'
MAX_BYTES = 256 * 1024
MAX_PACKAGE = 64 * 1024 * 1024
FIRMWARE_IMAGE = 'AssetData/Firmware.acsw/firmware.uarp'
PLIST_DTD = '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">'
ASSET_KEYS = frozenset('''Build DeviceName FirmwareBundle FirmwareVersionBuild FirmwareVersionMajor
    FirmwareVersionMinor FirmwareVersionRelease FormatVersion TrainName _CompressionAlgorithm
    _DownloadSize _IsZipStreamable _MasteredVersion _Measurement _Measurement-SHA256 _MeasurementAlgorithm
    _UnarchivedSize __BaseURL __CanUseLocalCacheServer __RelativePath __override_dupe__'''.split())


def _download(host, path, limit, seconds, output):
    """Direct HTTPS only. http.client does not follow redirects."""
    deadline = time.monotonic() + seconds
    conn = http.client.HTTPSConnection(host, timeout=8)
    try:
        conn.request('GET', path, headers={'Accept-Encoding': 'identity'})
        sock = conn.sock
        with conn.getresponse() as response:
            if response.status != 200:
                raise RuntimeError(f'Apple firmware request returned HTTP {response.status}')
            read = 0
            while not response.isclosed():
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError('Apple firmware request timed out')
                sock.settimeout(min(8, remaining))
                chunk = response.read1(min(32 * 1024, limit + 1 - read))
                if not chunk:
                    return read
                read += len(chunk)
                if read > limit:
                    raise RuntimeError('Apple firmware response exceeds the expected length')
                output.write(chunk)
            return read
    except http.client.HTTPException as error:
        raise RuntimeError('Could not read the Apple firmware response') from error
    finally:
        conn.close()


def fetch_catalog():
    data = io.BytesIO()
    _download(HOST, PATH, MAX_BYTES, 20, data)
    return data.getvalue()


def public_build(version1, version3):
    """Use the same public build field precedence as LibrePods."""
    for candidate in (version3.strip(), version1.strip()):
        human = re.fullmatch(r'([0-9]{1,2})[A-Z][0-9]+[a-z]?', candidate)
        if human and int(human[1]) > 0:
            return candidate
        if re.fullmatch(r'[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}', candidate):
            major, minor, patch = map(int, candidate.split('.'))
            if 1 <= major <= 99 and max(minor, patch) <= 255:
                return candidate
    if re.fullmatch(r'[0-9]{1,10}', version3):
        packed = int(version3)
        major = packed >> 20
        if 1 <= major <= 99 and packed & 15 == 0:
            return f'{major}{chr(65 + (packed >> 16 & 15))}{packed >> 4 & 4095}'
    return None


def release_order(build):
    match = re.fullmatch(r'([1-9][0-9]?)([A-Z])([0-9]{1,5})', build or '')
    if match is None:
        raise ValueError('Public build cannot be compared to an Apple release')
    return int(match[1]), match[2], int(match[3])


def _fields(node):
    if node.tag != 'dict' or len(node) % 2:
        raise ValueError('expected a property list dictionary')
    fields = {}
    for key, value in zip(node[::2], node[1::2]):
        if key.tag != 'key' or len(key) or not key.text or key.text in fields:
            raise ValueError('invalid property list key')
        fields[key.text] = value
    return fields


def _value(fields, key, tag):
    value = fields.get(key)
    if value is None or value.tag != tag or len(value) or value.text is None:
        raise ValueError(f'invalid {key}')
    return value.text.strip()


@dataclass(frozen=True)
class Asset:
    build: str
    url: str
    size: int
    sha1: bytes
    sha256: bytes | None


def _asset(node):
    fields = _fields(node)
    if (fields.keys() - ASSET_KEYS or _value(fields, 'DeviceName', 'string') != 'A3064' or
            _value(fields, 'FormatVersion', 'integer') != '1' or
            _value(fields, '_CompressionAlgorithm', 'string') != 'zip' or
            _value(fields, '_MeasurementAlgorithm', 'string') != 'SHA-1'):
        raise ValueError('unrecognized asset conditions or model')
    base = _value(fields, '__BaseURL', 'string')
    path = _value(fields, '__RelativePath', 'string')
    if (not re.fullmatch(r'https://updates\.cdn-apple\.com/(?:[A-Za-z0-9_-]+/)+', base) or
            not re.fullmatch(rf'{FOLDER}/(?:[0-9a-f]{{40}}|[0-9a-f]{{64}})\.zip', path)):
        raise ValueError('invalid Apple firmware location')
    size = int(_value(fields, '_DownloadSize', 'integer'))
    def digest(key, length):
        value = base64.b64decode(''.join(_value(fields, key, 'data').split()), validate=True)
        if len(value) != length:
            raise ValueError('invalid catalog digest length')
        return value
    if size <= 0:
        raise ValueError('invalid archive size')
    return Asset(_value(fields, 'Build', 'string'), base + path, size, digest('_Measurement', 20),
                 digest('_Measurement-SHA256', 32) if '_Measurement-SHA256' in fields else None)


def _plist(data, limit):
    if not 0 < len(data) <= limit:
        raise ValueError('invalid property list size')
    xml = data.decode('utf-8').replace(PLIST_DTD, '', 1)
    if '<!DOCTYPE' in xml or '<!ENTITY' in xml or '\x00' in xml:
        raise ValueError('unsupported XML declaration')
    root = ET.fromstring(xml)
    if root.tag != 'plist' or len(root) != 1:
        raise ValueError('invalid property list')
    return _fields(root[0])


def latest_asset(data):
    """Accept only a single unambiguous newest entry for the selected catalog."""
    try:
        catalog = _plist(data, MAX_BYTES)
        if (_value(catalog, 'AssetType', 'string') != ASSET_TYPE or
                _value(catalog, 'FormatVersion', 'integer') != '1' or
                'Assets' not in catalog or catalog['Assets'].tag != 'array'):
            raise ValueError('catalog does not match the model')
        candidates = {}
        for node in catalog['Assets']:
            asset = _asset(node)
            candidates.setdefault(release_order(asset.build), set()).add(asset)
        if not candidates or len(candidates[max(candidates)]) != 1:
            raise ValueError('missing or ambiguous newest build')
        return next(iter(candidates[max(candidates)]))
    except (ValueError, ET.ParseError) as error:
        raise RuntimeError('Apple catalog could not establish an applicable firmware build') from error


def _check_bundle(archive, asset):
    prefix = 'AssetData/Firmware.acsw/'
    entries = archive.namelist()
    if entries.count(prefix + 'Info.plist') != 1 or entries.count(FIRMWARE_IMAGE) != 1:
        raise ValueError('missing or duplicate firmware bundle entries')
    with archive.open(prefix + 'Info.plist') as file:
        info = _plist(file.read(8193), 8192)
    if (_value(info, 'CFBundleIdentifier', 'string') != 'com.apple.accessory.updater.payload.A3064' or
            _value(info, 'FirmwareImageFile', 'string') != 'firmware.uarp'):
        raise ValueError('bundle is not the expected firmware for AirPods Pro 3')
    with archive.open(FIRMWARE_IMAGE) as file:
        header = file.read(44)
        if len(header) != 44:
            raise ValueError('incomplete firmware header')
        version, head, size, major, branch, revision, suffix, meta, meta_size, table, rows = struct.unpack('>11I', header)
        if (version != 3 or head != 44 or not 44 <= size <= MAX_PACKAGE - asset.size or
                size > archive.getinfo(FIRMWARE_IMAGE).file_size or branch > 25 or suffix or
                asset.build != f'{major}{chr(65 + branch)}{revision}' or meta + meta_size > size or
                table != 44 or not 40 <= rows <= 40 * 65535 or rows % 40 or table + rows > size):
            raise ValueError('firmware header does not match the catalog build')
        table_data = file.read(rows)
        if len(table_data) != rows:
            raise ValueError('incomplete firmware table')
        has_earbud_image = False
        for width, tag, meta, meta_size, offset, length in struct.iter_unpack('>2I16x4I', table_data):
            if width != 40 or meta + meta_size > size or offset + length > size:
                raise ValueError('invalid firmware table')
            has_earbud_image |= tag == 0x46544142 and length > 0
        if not has_earbud_image:
            raise ValueError('no earbud firmware image')
    return size


@contextmanager
def verified_firmware(asset):
    """Yield the bounded SuperBinary image from the exact Apple archive."""
    cdn = 'updates.cdn-apple.com'
    match = re.fullmatch(rf'https://updates\.cdn-apple\.com(/(?:[A-Za-z0-9_-]+/)+{FOLDER}/(?:[0-9a-f]{{40}}|[0-9a-f]{{64}})\.zip)', asset.url)
    if not match or not 1 <= asset.size <= MAX_PACKAGE - 44 or not asset.sha256 or len(asset.sha256) != 32:
        raise RuntimeError('Catalog entry lacks a verifiable AirPods Pro 3 archive')
    with tempfile.TemporaryFile() as file:
        if _download(cdn, match[1], asset.size, 180, file) != asset.size:
            raise RuntimeError('Apple firmware archive length does not match the catalog')
        file.seek(0)
        digest = hashlib.sha256()
        for chunk in iter(lambda: file.read(64 * 1024), b''):
            digest.update(chunk)
        if digest.digest() != asset.sha256:
            raise RuntimeError('Apple firmware archive SHA-256 does not match the catalog')
        with tempfile.TemporaryFile() as firmware:
            try:
                with zipfile.ZipFile(file) as archive:
                    remaining = _check_bundle(archive, asset)
                    with archive.open(FIRMWARE_IMAGE) as source:
                        while remaining:
                            chunk = source.read(min(remaining, 64 * 1024))
                            if not chunk:
                                raise ValueError('incomplete firmware image')
                            firmware.write(chunk)
                            remaining -= len(chunk)
            except (ValueError, zipfile.BadZipFile, ET.ParseError, EOFError) as error:
                raise RuntimeError('Apple firmware bundle does not match the catalog') from error
            firmware.seek(0)
            yield firmware


def verify_download(asset):
    with verified_firmware(asset):
        pass
