#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage Xiaomi 13 (fuxi) SM8550 Titan 780 ICP firmware (CAMERA_ICP.mbn) for the Data addon."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil

DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
CAMERA_ICP_BYTES = 520856
CAMERA_ICP_SHA256 = '30da931f0c4371c34e144e072774708537218c999c51de472e02b1d88f1c72f1'
FIRMWARE_PREFIX = 'firmware'
REL_PATH = Path('qcom/sm8550/fuxi/CAMERA_ICP.mbn')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument(
        '--source',
        type=Path,
        default=DEVICE / '.cache/firmware/fuxi/CAMERA_ICP.mbn',
        help='Extracted CAMERA_ICP.mbn path',
    )
    args = parser.parse_args()

    src = args.source.expanduser().resolve()
    if src.is_dir():
        for cand in (
            src / 'CAMERA_ICP.mbn',
            src / 'fuxi/CAMERA_ICP.mbn',
            src / 'qcom/sm8550/fuxi/CAMERA_ICP.mbn',
        ):
            if cand.is_file():
                src = cand
                break
    if not src.is_file():
        raise SystemExit(
            f'Missing fuxi camera ICP firmware {src} '
            '(run scripts/download-fuxi-firmware.py && scripts/extract-fuxi-firmware.py)'
        )

    blob = src.read_bytes()
    digest = hashlib.sha256(blob).hexdigest()
    if len(blob) != CAMERA_ICP_BYTES or digest != CAMERA_ICP_SHA256:
        raise SystemExit(
            f'CAMERA_ICP.mbn mismatch: got {len(blob)} B sha256={digest}, '
            f'want {CAMERA_ICP_BYTES} B sha256={CAMERA_ICP_SHA256}'
        )

    out = args.output.resolve()
    dest = out / FIRMWARE_PREFIX / REL_PATH
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dest)
    dest.chmod(0o644)

    report = {
        'staged': True,
        'firmware_prefix': FIRMWARE_PREFIX,
        'directory': FIRMWARE_PREFIX,
        'file': REL_PATH.as_posix(),
        'bytes': len(blob),
        'sha256': digest,
    }
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'Staged fuxi camera ICP firmware: {dest} ({len(blob)} B)')


if __name__ == '__main__':
    main()
