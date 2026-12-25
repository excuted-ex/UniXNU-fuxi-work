#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile dts/fuxi.dts (+ SM8550 common dts include dir) to build/fuxi/fuxi.dtb for boot.img."""
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path.cwd().resolve()
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()


def find_sm8550_dts() -> Path:
    candidates = [
        ROOT / 'socs/sm8550/dts',
        DEVICE / 'socs/sm8550/dts',
        ROOT.parent / 'UniXNU-sm8550-common/dts',
        DEVICE.parent / 'UniXNU-sm8550-common/dts',
    ]
    plat_link = ROOT / 'kits/Sm8550Platform'
    if plat_link.exists():
        resolved = plat_link.resolve()
        if len(resolved.parents) >= 2:
            candidates.insert(0, resolved.parents[1] / 'dts')
    for base in (ROOT, *ROOT.parents):
        feeds = base / 'feeds'
        if feeds.is_dir():
            for d in sorted(feeds.glob('sm8550-*')):
                candidates.append(d / 'dts')
        out_feeds = base / 'out/feeds'
        if out_feeds.is_dir():
            for d in sorted(out_feeds.glob('sm8550-*')):
                candidates.append(d / 'dts')
    for c in candidates:
        if (c / 'sm8550.dtsi').is_file():
            return c.resolve()
    raise SystemExit('Cannot locate sm8550.dtsi (run unixnu fetch first)')


def main() -> None:
    dts = DEVICE / 'dts/fuxi.dts'
    if not dts.is_file():
        raise SystemExit(f'Missing board DTS: {dts}')
    inc = find_sm8550_dts()
    out_dir = ROOT / 'build/fuxi'
    out_dir.mkdir(parents=True, exist_ok=True)
    out_dtb = out_dir / 'fuxi.dtb'
    subprocess.run([
        'dtc', '-@', '-I', 'dts', '-O', 'dtb',
        '-i', str(inc), '-i', str(dts.parent),
        '-o', str(out_dtb), str(dts),
    ], check=True)
    print(f'Compiled {out_dtb} ({out_dtb.stat().st_size} bytes)')


if __name__ == '__main__':
    main()
