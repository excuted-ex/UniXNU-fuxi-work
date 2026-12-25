#!/usr/bin/env python3
"""Stage signed BlueTool, native bluetoothd, QcaBTType0.dylib, and pinned WCN7850 Bluetooth firmware."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

DEVICE = Path(__file__).resolve().parents[1]


def find_qca_bluetooth(explicit, unixnu):
    if explicit:
        p = Path(explicit).expanduser().resolve()
        if (p / 'include/qbt.h').is_file():
            return p
        raise SystemExit(f'QcaBluetooth missing include/qbt.h: {p}')
    candidates = []
    if os.environ.get('QCA_BLUETOOTH_DIR'):
        candidates.append(Path(os.environ['QCA_BLUETOOTH_DIR']))
    candidates.append(DEVICE / 'drivers/QcaBluetooth')
    candidates.append(unixnu / 'drivers/QcaBluetooth')
    feeds = unixnu / 'out/feeds'
    if feeds.is_dir():
        candidates.extend(sorted(feeds.glob('QcaBluetooth-*')))
    for c in candidates:
        if (c / 'include/qbt.h').is_file():
            return c.resolve()
    raise SystemExit('Cannot locate QcaBluetooth component checkout; pass --component or run unixnu fetch')


def main():
    default_pagesize = int(os.environ.get('UNIXNU_PAGE_SIZE') or '16384')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('target', choices=('ios27', 'macos27'))
    parser.add_argument('--unixnu', type=Path, default=DEVICE.parent / 'UniXNU')
    parser.add_argument('--os-root', type=Path, default=None, help='Mounted OS root containing usr/sbin/bluetoothd')
    parser.add_argument('--bluetoothd', type=Path, default=None, help='Direct path to original usr/sbin/bluetoothd')
    parser.add_argument('--component', type=Path, default=None, help='Path to resolved QcaBluetooth checkout')
    parser.add_argument('--firmware-source', type=Path, default=DEVICE / '.cache/firmware/qca')
    parser.add_argument('--pagesize', type=int, default=default_pagesize, choices=(4096, 16384),
                        help='Code-signature page size in bytes (default: UNIXNU_PAGE_SIZE or 16384)')
    args = parser.parse_args()

    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    (out / 'report.json').unlink(missing_ok=True)

    unixnu = args.unixnu.expanduser().resolve()
    component = find_qca_bluetooth(args.component, unixnu)

    bluetoothd = args.bluetoothd
    if bluetoothd is None:
        if args.os_root is None:
            parser.error('Pass either --bluetoothd or --os-root')
        bluetoothd = args.os_root / 'usr/sbin/bluetoothd'
    bluetoothd = bluetoothd.expanduser().resolve()
    if not bluetoothd.is_file():
        raise SystemExit(f'Missing original bluetoothd: {bluetoothd}')

    bt_bytes = bluetoothd.read_bytes()
    bt_sha = hashlib.sha256(bt_bytes).hexdigest()
    print(f'Original bluetoothd: {bluetoothd} ({len(bt_bytes)} bytes, sha256={bt_sha})')

    userland = out / 'userland'
    subprocess.run(
        [sys.executable, str(component / 'tools/build-userland.py'), str(userland),
         '--bluetoothd', str(bluetoothd), '--os', args.target, '--pagesize', str(args.pagesize)],
        check=True,
    )
    subprocess.run(
        [sys.executable, str(DEVICE / 'scripts/stage-bluetooth-firmware.py'), str(out),
         '--source', str(args.firmware_source), '--fetch'],
        check=True,
    )

    firmware = json.loads((out / 'bluetooth-firmware.json').read_text())
    report = json.loads((userland / 'report.json').read_text())
    names = ('sbin', 'lib') if args.target == 'macos27' else ('bluetooth-bin', 'bluetooth-lib')
    report['directories'] = {
        names[0]: 'userland/bin',
        names[1]: 'userland/lib',
        firmware['firmware_prefix']: firmware['firmware_prefix'],
    }
    report['firmware'] = firmware
    marker = {
        'native_input_sha256': report['native_input_sha256'],
        'files': {name: item['sha256'] for name, item in report['files'].items()},
    }
    marker_path = userland / 'bin/QcaBluetooth.runtime'
    marker_path.write_text(json.dumps(marker, sort_keys=True) + '\n')
    report['runtime_marker_sha256'] = hashlib.sha256(marker_path.read_bytes()).hexdigest()
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'Staged Bluetooth runtime: {out}')


if __name__ == '__main__':
    main()
