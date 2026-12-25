#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Extract only the small Xiaomi 13 (fuxi) firmware blobs from the official HyperOS ROM archive.

Extracts from images/super.img (Android sparse + LP dynamic partitions -> odm/vendor EROFS),
images/BTFM.bin (FAT16), and images/NON-HLOS.bin (FAT16):
  - a740_zap.mbn      (odm/firmware/a740_zap.mbn)
  - vpu30_4v.mbn      (odm/firmware/vpu30_4v.mbn)
  - CAMERA_ICP.mbn    (odm/firmware/CAMERA_ICP.mbn)
  - a740_sqe.fw       (vendor/firmware/a740_sqe.fw)
  - gmu_gen70200.bin  (vendor/firmware/gmu_gen70200.bin)
  - sensors-pack.bin  (built from odm/etc/sensors/config/*.json via QcomQshSensors/scripts/make-sensor-pack.py)
  - qca/hmtbtfw20.tlv & qca/hmtnv20.bin (from BTFM.bin)
  - kiwi/*            (from NON-HLOS.bin, optional WLAN firmware backup)

Immediately deletes temporary super.img/BTFM.bin/NON-HLOS.bin and (with --delete-archive) the
8.4 GiB .tgz archive so only <25 MiB of verified firmware remains in .cache/firmware/fuxi/.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import tomllib

DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
CACHE_DIR = DEVICE / '.cache/firmware/fuxi'
BOARD_PATH = DEVICE / 'board.toml'

# Verified OS3.0.310.0.WMCCNXM firmware digests.
PINNED_FILES = {
    'a740_zap.mbn': (12088, 'c6e6297e05dd3e97d65fa230d9a19064a6a387fec9628246ef819ff480efa282'),
    'vpu30_4v.mbn': (2306664, '94103850a492aef02590620313a9b45ab6314dcb08fe757b1d4fcc1a2586e03d'),
    'CAMERA_ICP.mbn': (520856, '30da931f0c4371c34e144e072774708537218c999c51de472e02b1d88f1c72f1'),
    'a740_sqe.fw': (76724, '96fee336424b139100fc60b5b45a907360e4b3936d7e1d00406b9bd80ca48473'),
    'gmu_gen70200.bin': (66844, '1a2a419c39046d3141fc5fed5aa7f971de2db40cc7a1d89693c3e26fad64dd98'),
    'qca/hmtbtfw20.tlv': (None, 'e757354efe4af4260b47ca98da9023e8d90120f3652e836dfb2b72c5d9fb2720'),
    'qca/hmtnv20.bin': (None, '8c54ce84da45b71d8d5ec4063cd3d508a4083e0dd0dfb9e11fb7baed383a51e4'),
}

SPARSE_MAGIC = 0xED26FF3A
CHUNK_RAW = 0xCAC1
CHUNK_FILL = 0xCAC2
CHUNK_DONT_CARE = 0xCAC3
CHUNK_CRC32 = 0xCAC4

LP_GEOMETRY_MAGIC = 0x616C4467
LP_HEADER_MAGIC = 0x414C5030
LP_GEOMETRY_OFFSET = 4096
LP_PRIMARY_METADATA_OFFSET = 4096 + 4096 + 4096  # primary geometry (4K) + backup geometry (4K) = 12288


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(4 * 1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def already_extracted(url: str) -> bool:
    manifest = CACHE_DIR / 'extracted.json'
    if not manifest.is_file():
        return False
    try:
        record = json.loads(manifest.read_text())
    except Exception:
        return False
    if record.get('source_url') != url:
        return False
    files = record.get('files', {})
    if not files or not all(rel in files for rel in PINNED_FILES):
        return False
    for rel, (exp_bytes, exp_sha) in PINNED_FILES.items():
        info = files.get(rel) or {}
        if (exp_bytes is not None and info.get('bytes') != exp_bytes) or info.get('sha256') != exp_sha:
            return False
    for rel, info in files.items():
        p = CACHE_DIR / rel
        if not p.is_file() or p.stat().st_size != info.get('bytes') or sha256_file(p) != info.get('sha256'):
            return False
    return True


class SparseReader:
    """Random-access reader over an Android sparse image without materializing raw gigabytes."""

    def __init__(self, path: Path):
        self.fp = path.open('rb')
        hdr = self.fp.read(28)
        magic, major, minor, hdr_sz, chunk_hdr_sz, blk_sz, total_blks, total_chunks, _ = struct.unpack('<IHHHHIIII', hdr)
        if magic != SPARSE_MAGIC or major != 1:
            self.sparse = False
            self.fp.seek(0, os.SEEK_END)
            self.size = self.fp.tell()
            self.chunks = []
            return
        self.sparse = True
        self.blk_sz = blk_sz
        self.size = total_blks * blk_sz
        self.chunks = []  # (out_start, out_end, kind, data_off_or_fill)
        pos = hdr_sz
        out_off = 0
        for _ in range(total_chunks):
            self.fp.seek(pos)
            chdr = self.fp.read(12)
            ctype, _, chunk_blks, total_sz = struct.unpack('<HHII', chdr)
            data_off = pos + chunk_hdr_sz
            out_len = chunk_blks * blk_sz
            if ctype == CHUNK_RAW:
                self.chunks.append((out_off, out_off + out_len, CHUNK_RAW, data_off))
            elif ctype == CHUNK_FILL:
                self.fp.seek(data_off)
                fill = self.fp.read(4)
                self.chunks.append((out_off, out_off + out_len, CHUNK_FILL, fill))
            elif ctype == CHUNK_DONT_CARE:
                self.chunks.append((out_off, out_off + out_len, CHUNK_DONT_CARE, None))
            elif ctype == CHUNK_CRC32:
                pass
            else:
                raise SystemExit(f'Unsupported sparse chunk type {ctype:#x}')
            out_off += out_len
            pos += total_sz

    def close(self) -> None:
        self.fp.close()

    def _find_idx(self, off: int) -> int:
        lo, hi = 0, len(self.chunks) - 1
        while lo <= hi:
            mid = (lo + hi) // 2
            s, e, _, _ = self.chunks[mid]
            if off < s:
                hi = mid - 1
            elif off >= e:
                lo = mid + 1
            else:
                return mid
        return len(self.chunks)

    def read_at(self, offset: int, length: int) -> bytes:
        if not self.sparse:
            self.fp.seek(offset)
            return self.fp.read(length)
        out = bytearray()
        cur = offset
        end = offset + length
        idx = self._find_idx(cur)
        while cur < end and idx < len(self.chunks):
            s, e, kind, val = self.chunks[idx]
            take = min(end, e) - cur
            if kind == CHUNK_RAW:
                self.fp.seek(val + (cur - s))
                out.extend(self.fp.read(take))
            elif kind == CHUNK_FILL:
                reps = (take + 3) // 4
                block = (val * reps)[:take]
                out.extend(block)
            else:
                out.extend(b'\x00' * take)
            cur += take
            idx += 1
        if len(out) < length:
            out.extend(b'\x00' * (length - len(out)))
        return bytes(out)

    def dump_extents(self, extents: list[tuple[int, int]], dest: Path) -> None:
        with dest.open('wb') as out:
            for start_sector, num_sectors in extents:
                byte_off = start_sector * 512
                remaining = num_sectors * 512
                while remaining > 0:
                    step = min(remaining, 4 * 1024 * 1024)
                    out.write(self.read_at(byte_off, step))
                    byte_off += step
                    remaining -= step


def parse_lp_partitions(reader: SparseReader) -> dict[str, list[tuple[int, int]]]:
    """Parse Android liblp dynamic partition table from super.img."""
    geom = reader.read_at(LP_GEOMETRY_OFFSET, 64)
    gmagic, gsize = struct.unpack_from('<II', geom, 0)
    if gmagic != LP_GEOMETRY_MAGIC:
        raise SystemExit(f'Invalid super.img LP geometry magic {gmagic:#x}')
    meta_max_size = struct.unpack_from('<I', geom, 40)[0]

    hdr = reader.read_at(LP_PRIMARY_METADATA_OFFSET, 256)
    hmagic, major, minor, hdr_size = struct.unpack_from('<IHHI', hdr, 0)
    if hmagic != LP_HEADER_MAGIC:
        raise SystemExit(f'Invalid super.img LP metadata header magic {hmagic:#x}')
    tables_size = struct.unpack_from('<I', hdr, 44)[0]

    # Table descriptors at header offset 80: partitions(12), extents(12), groups(12), block_devices(12)
    p_off, p_num, p_esize = struct.unpack_from('<III', hdr, 80)
    e_off, e_num, e_esize = struct.unpack_from('<III', hdr, 92)
    tables = reader.read_at(LP_PRIMARY_METADATA_OFFSET + hdr_size, max(tables_size, meta_max_size))

    extents = []
    for i in range(e_num):
        base = e_off + i * e_esize
        num_sectors, target_type, target_data, _ = struct.unpack_from('<QIQI', tables, base)
        extents.append((target_type, target_data, num_sectors))

    partitions: dict[str, list[tuple[int, int]]] = {}
    for i in range(p_num):
        base = p_off + i * p_esize
        name = tables[base:base + 36].split(b'\x00', 1)[0].decode('ascii', errors='ignore')
        first_ext, num_ext = struct.unpack_from('<II', tables, base + 40)
        part_extents = []
        for j in range(first_ext, first_ext + num_ext):
            ttype, tdata, nsec = extents[j]
            if ttype == 0:  # LP_TARGET_TYPE_LINEAR
                part_extents.append((tdata, nsec))
        if part_extents:
            partitions[name] = part_extents
    return partitions


def find_erofs_tool() -> str:
    for name in ('fsck.erofs', 'dump.erofs'):
        found = shutil.which(name)
        if found:
            return found
    for prefix in ('/opt/homebrew/bin', '/usr/local/bin'):
        for name in ('fsck.erofs', 'dump.erofs'):
            p = Path(prefix) / name
            if p.is_file():
                return str(p)
    raise SystemExit('Missing fsck.erofs (install with: brew install erofs-utils)')


def extract_erofs_files(img_path: Path, extract_dir: Path, targets: list[str]) -> None:
    tool = find_erofs_tool()
    extract_dir.mkdir(parents=True, exist_ok=True)
    if Path(tool).name == 'fsck.erofs':
        subprocess.run([tool, f'--extract={extract_dir}', '--overwrite', str(img_path)], check=True,
                       stdout=subprocess.DEVNULL)
    else:
        for rel in targets:
            out = extract_dir / rel.lstrip('/')
            out.parent.mkdir(parents=True, exist_ok=True)
            subprocess.run([tool, '--cat', f'--path=/{rel.lstrip("/")}', str(img_path)],
                           stdout=out.open('wb'), check=True)


def extract_fat_member(fat_img: Path, fat_path: str, dest: Path) -> bool:
    dest.parent.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, MTOOLS_SKIP_CHECK='1')
    res = subprocess.run(['mcopy', '-n', '-o', '-i', str(fat_img), f'::{fat_path}', str(dest)],
                         env=env, capture_output=True)
    return res.returncode == 0 and dest.is_file()


def main() -> None:
    global DEVICE, CACHE_DIR, BOARD_PATH
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', type=Path, default=None, help='Device repository root')
    parser.add_argument('--delete-archive', action='store_true',
                        help='Delete the 8.4 GiB .tgz archive immediately after verified extraction')
    parser.add_argument('--archive', type=Path, default=None,
                        help='Explicit path to fuxi fastboot .tgz archive')
    args = parser.parse_args()
    if args.device is not None:
        DEVICE = args.device.expanduser().resolve()
        CACHE_DIR = DEVICE / '.cache/firmware/fuxi'
        BOARD_PATH = DEVICE / 'board.toml'

    image = tomllib.load(BOARD_PATH.open('rb'))['firmware']['image']
    url = image['url']
    if already_extracted(url):
        print('fuxi firmware inputs already extracted; nothing to do')
        return

    local_env = os.environ.get('FUXI_ROM_ARCHIVE', '').strip()
    archive = args.archive or (Path(local_env) if local_env else (CACHE_DIR / url.rsplit('/', 1)[1]))
    archive = archive.expanduser().resolve()
    if not archive.is_file():
        raise SystemExit(f'Missing ROM archive: {archive} (run scripts/download-fuxi-firmware.py first)')

    started = time.monotonic()
    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='fuxi-fw-extract-', dir=CACHE_DIR) as td:
        work = Path(td)
        # List archive members quickly and extract ONLY images/super.img, images/BTFM.bin, images/NON-HLOS.bin.
        listing = subprocess.check_output(['tar', '-tzf', str(archive)], text=True).splitlines()
        want = [m for m in listing if Path(m).name in ('super.img', 'BTFM.bin', 'NON-HLOS.bin')]
        if not any(Path(m).name == 'super.img' for m in want):
            raise SystemExit(f'No images/super.img found inside {archive.name}')
        print(f'Extracting {len(want)} partition images from {archive.name}...', flush=True)
        subprocess.run(['tar', '-xzf', str(archive), '-C', str(work), *want], check=True)

        extracted_map = {Path(m).name: work / m for m in want}
        super_path = extracted_map['super.img']
        reader = SparseReader(super_path)
        try:
            parts = parse_lp_partitions(reader)
            odm_name = next((n for n in ('odm_a', 'odm_b', 'odm') if n in parts), None)
            vendor_name = next((n for n in ('vendor_a', 'vendor_b', 'vendor') if n in parts), None)
            if not odm_name or not vendor_name:
                raise SystemExit(f'super.img missing odm/vendor partitions (found: {sorted(parts)})')
            odm_img = work / 'odm.img'
            vendor_img = work / 'vendor.img'
            print(f'Dumping {odm_name} and {vendor_name} from sparse super.img...', flush=True)
            reader.dump_extents(parts[odm_name], odm_img)
            reader.dump_extents(parts[vendor_name], vendor_img)
        finally:
            reader.close()
        super_path.unlink(missing_ok=True)

        odm_dir = work / 'odm-root'
        vendor_dir = work / 'vendor-root'
        extract_erofs_files(
            odm_img,
            odm_dir,
            ['firmware/a740_zap.mbn', 'firmware/vpu30_4v.mbn', 'firmware/CAMERA_ICP.mbn'],
        )
        odm_img.unlink(missing_ok=True)
        extract_erofs_files(vendor_img, vendor_dir, ['firmware/a740_sqe.fw', 'firmware/gmu_gen70200.bin'])
        vendor_img.unlink(missing_ok=True)

        copies = [
            (odm_dir / 'firmware/a740_zap.mbn', CACHE_DIR / 'a740_zap.mbn'),
            (odm_dir / 'firmware/vpu30_4v.mbn', CACHE_DIR / 'vpu30_4v.mbn'),
            (odm_dir / 'firmware/CAMERA_ICP.mbn', CACHE_DIR / 'CAMERA_ICP.mbn'),
            (vendor_dir / 'firmware/a740_sqe.fw', CACHE_DIR / 'a740_sqe.fw'),
            (vendor_dir / 'firmware/gmu_gen70200.bin', CACHE_DIR / 'gmu_gen70200.bin'),
        ]
        for src, dst in copies:
            if not src.is_file():
                raise SystemExit(f'Expected extracted firmware file missing: {src}')
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)

        # Build sensors-pack.bin from odm/etc/sensors/config/*.json + vendor/etc/sensors if present.
        sensor_stage = work / 'sensor-stage'
        if (odm_dir / 'etc/sensors').is_dir():
            shutil.copytree(odm_dir / 'etc/sensors', sensor_stage / 'odm', dirs_exist_ok=True)
        if (vendor_dir / 'etc/sensors').is_dir():
            shutil.copytree(vendor_dir / 'etc/sensors', sensor_stage / 'vendor', dirs_exist_ok=True)
        pack_tool = DEVICE / 'drivers/QcomQshSensors/scripts/make-sensor-pack.py'
        if pack_tool.is_file() and sensor_stage.is_dir():
            subprocess.run([sys.executable, str(pack_tool), str(sensor_stage), str(CACHE_DIR / 'sensors-pack.bin')], check=True)

        # Extract Bluetooth firmware from BTFM.bin (FAT16).
        if 'BTFM.bin' in extracted_map:
            btfm = extracted_map['BTFM.bin']
            for name in ('hmtbtfw20.tlv', 'hmtnv20.bin'):
                extract_fat_member(btfm, f'/image/{name}', CACHE_DIR / 'qca' / name)
            btfm.unlink(missing_ok=True)

        # Extract WCN7850/kiwi reference files from NON-HLOS.bin if present.
        if 'NON-HLOS.bin' in extracted_map:
            non_hlos = extracted_map['NON-HLOS.bin']
            kiwi_dir = CACHE_DIR / 'kiwi'
            kiwi_dir.mkdir(parents=True, exist_ok=True)
            env = dict(os.environ, MTOOLS_SKIP_CHECK='1')
            subprocess.run(['mcopy', '-n', '-o', '-s', '-i', str(non_hlos), '::/image/kiwi/*', str(kiwi_dir)],
                           env=env, capture_output=True)
            non_hlos.unlink(missing_ok=True)

    # Verify all pinned digests.
    recorded = {}
    for rel, (exp_bytes, exp_sha) in PINNED_FILES.items():
        path = CACHE_DIR / rel
        if not path.is_file():
            raise SystemExit(f'Missing extracted firmware blob: {path}')
        actual_bytes = path.stat().st_size
        actual_sha = sha256_file(path)
        if (exp_bytes is not None and actual_bytes != exp_bytes) or actual_sha != exp_sha:
            raise SystemExit(
                f'Firmware digest mismatch for {rel}: got {actual_bytes} B sha256={actual_sha}, '
                f'expected {exp_bytes} B sha256={exp_sha}'
            )
        recorded[rel] = {'bytes': actual_bytes, 'sha256': actual_sha}

    pack_path = CACHE_DIR / 'sensors-pack.bin'
    if pack_path.is_file():
        recorded['sensors-pack.bin'] = {'bytes': pack_path.stat().st_size, 'sha256': sha256_file(pack_path)}

    manifest = {
        'source_url': url,
        'archive_bytes': int(image['bytes']),
        'files': recorded,
        'seconds': round(time.monotonic() - started, 2),
        'archive_deleted': False,
    }
    manifest_path = CACHE_DIR / 'extracted.json'
    manifest_path.write_text(json.dumps(manifest, indent=2) + '\n')

    if args.delete_archive and not local_env and archive.parent == CACHE_DIR:
        archive.unlink(missing_ok=True)
        for ranges in CACHE_DIR.glob('*.tgz.ranges.json'):
            ranges.unlink(missing_ok=True)
        manifest['archive_deleted'] = True
        manifest_path.write_text(json.dumps(manifest, indent=2) + '\n')

    total_kb = sum(v['bytes'] for v in recorded.values()) / 1024
    print(f'Extracted & verified {len(recorded)} fuxi firmware inputs ({total_kb:.1f} KiB); archive_deleted={manifest["archive_deleted"]}', flush=True)


if __name__ == '__main__':
    main()
