#!/usr/bin/env python3
"""Stage pinned WCN7850 Bluetooth firmware under the kernel's Data addon prefix."""
import argparse
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import tempfile
import time
import urllib.request

DEVICE = Path(__file__).resolve().parents[1]
VALID_NAME = re.compile(r'hmtbtfw[0-9a-f]{2}\.tlv|hmtnv[0-9a-f]{2}\.(bin|b[0-9a-f]{2,4})')


def fetch(req: urllib.request.Request) -> bytes:
    """The whole answer. A short loss of the network must not end a build that already ran for an hour."""
    for attempt in range(8):
        try:
            with urllib.request.urlopen(req, timeout=120) as response:
                return response.read()
        except (OSError, http.client.HTTPException) as error:   # URLError, timeouts, resets, a cut answer; HTTPError of 4xx ends it at once
            if attempt == 7 or 400 <= getattr(error, 'code', 0) < 500:
                raise
            print(f'  {req.full_url}: {error}, again in {5 << attempt} s', flush=True)
            time.sleep(5 << attempt)
    raise AssertionError


def raw_url(manifest, name):
    repo = manifest['repository'].rstrip('/')
    rev = manifest.get('revision') or manifest['commit']
    directory = manifest.get('directory', 'qca').strip('/')
    if 'gitlab.com/' in repo:
        return f'{repo}/-/raw/{rev}/{directory}/{name}'
    if 'github.com/' in repo:
        raw_repo = repo.replace('https://github.com/', 'https://raw.githubusercontent.com/')
        return f'{raw_repo}/{rev}/{directory}/{name}'
    raise SystemExit(f'Unsupported firmware repository URL: {repo}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--source', type=Path, default=DEVICE / '.cache/firmware/qca')
    parser.add_argument('--fetch', action='store_true', help='Fetch missing inputs from the pinned firmware repository')
    args = parser.parse_args()

    manifest = json.loads((DEVICE / 'firmware/bluetooth/manifest.json').read_text())
    prefix_match = re.search(
        r'^#define SHENG_BT_FIRMWARE_PREFIX "([^"]+)"$',
        (DEVICE / 'package/BluetoothFirmware.h').read_text(),
        re.M,
    )
    if not prefix_match:
        raise SystemExit('Missing SHENG_BT_FIRMWARE_PREFIX in package/BluetoothFirmware.h')
    prefix = prefix_match.group(1)

    source_dir = args.source.expanduser().resolve()
    fuxi_qca_dir = (DEVICE / '.cache/firmware/fuxi/qca').resolve()
    staged = {}
    for name, expected in manifest['files'].items():
        if not VALID_NAME.fullmatch(name):
            raise SystemExit(f'Unsupported Bluetooth firmware name: {name}')
        cached = source_dir / name
        fuxi_cached = fuxi_qca_dir / name
        fetched = False
        if fuxi_cached.is_file() and hashlib.sha256(fuxi_cached.read_bytes()).hexdigest() == expected['sha256']:
            data = fuxi_cached.read_bytes()
        elif cached.is_file():
            data = cached.read_bytes()
        elif args.fetch:
            req = urllib.request.Request(raw_url(manifest, name), headers={'User-Agent': 'UniXNU-fuxi/1.0'})
            data = fetch(req)
            fetched = True
        else:
            raise SystemExit(f'Missing cached Bluetooth firmware (pass --fetch): {cached}')

        if len(data) != expected['bytes'] or hashlib.sha256(data).hexdigest() != expected['sha256']:
            raise SystemExit(f'Bluetooth firmware identity mismatch: {name}')

        if fetched:
            source_dir.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=source_dir, prefix=name + '.', delete=False) as tmp:
                tmp_path = Path(tmp.name)
                tmp.write(data)
            try:
                os.replace(tmp_path, cached)
            finally:
                tmp_path.unlink(missing_ok=True)
        staged[name] = data

    out = args.output.resolve()
    destination = out / prefix
    destination.mkdir(parents=True, exist_ok=True)
    for name, data in staged.items():
        (destination / name).write_bytes(data)

    report = {
        'staged': True,
        'firmware_prefix': prefix,
        'files': manifest['files'],
        'repository': manifest['repository'],
        'revision': manifest.get('revision') or manifest['commit'],
        'hardware_verified': False,
    }
    (out / 'bluetooth-firmware.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'Staged Bluetooth firmware: {destination}')


if __name__ == '__main__':
    main()
