#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage Xiaomi 13 (fuxi) SM8550 Iris VPU firmware (vpu30_4v.mbn) for the Data addon."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil

DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
VPU_BYTES = 2306664
VPU_SHA256 = '94103850a492aef02590620313a9b45ab6314dcb08fe757b1d4fcc1a2586e03d'


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--source', type=Path, default=DEVICE / '.cache/firmware/fuxi/vpu30_4v.mbn',
                        help='Extracted vpu30_4v.mbn path')
    args = parser.parse_args()

    probe = (DEVICE / 'package/VideoProbe.cpp').read_text()
    m = re.search(r'kFirmware\[\]\s*=\s*"/private/var/ngpu/([^"]+)"', probe)
    if not m:
        raise SystemExit('Cannot locate kFirmware in package/VideoProbe.cpp')
    rel_file = Path(m.group(1))
    prefix = rel_file.parent.as_posix()

    src = args.source.expanduser().resolve()
    if src.is_dir():
        for cand in (src / 'vpu30_4v.mbn', src / 'fuxi/vpu30_4v.mbn', src / 'qcom/sm8550/fuxi/vpu30_4v.mbn'):
            if cand.is_file():
                src = cand
                break
    if not src.is_file():
        raise SystemExit(f'Missing fuxi VPU firmware {src} (run scripts/download-fuxi-firmware.py && scripts/extract-fuxi-firmware.py)')

    blob = src.read_bytes()
    digest = hashlib.sha256(blob).hexdigest()
    if len(blob) != VPU_BYTES or digest != VPU_SHA256:
        raise SystemExit(f'vpu30_4v.mbn mismatch: got {len(blob)} B sha256={digest}, want {VPU_BYTES} B sha256={VPU_SHA256}')

    out = args.output.resolve()
    dest_dir = out / prefix
    dest_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dest_dir / rel_file.name)

    report = {
        'staged': True,
        'firmware_prefix': prefix,
        'directory': prefix,
        'file': rel_file.name,
        'bytes': len(blob),
        'sha256': digest,
    }
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'Staged fuxi VPU firmware: {dest_dir / rel_file.name} ({len(blob)} B)')


if __name__ == '__main__':
    main()
