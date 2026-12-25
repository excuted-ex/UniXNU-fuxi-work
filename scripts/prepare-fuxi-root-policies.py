#!/usr/bin/env python3
"""Prepare verified-root policies and block hash tables for fuxi's OS profile.

On a first build before [root] and scripts/policies/<profile>/{OS,SystemOS} are
pinned in git, this script:
  1. Fetches and AEA-decrypts the OS and Cryptex1,SystemOS disk images via UniXNU's
     IPSW cache on macOS.
  2. Attaches each decrypted DMG read-only (without mounting), extracts its exact
     APFS volume UUID via diskutil, and streams the raw disk bytes to a temporary
     file.
  3. Runs UniXNU/scripts/make-root-policies.py against the build tree so all
     windows share one RSA-3072 owner key and pass the C block verifier.
  4. Exports the signed 544-byte headers, verification records, per-window
     <window>.vroot hash tables, and a [root] TOML snippet under <work>/fuxi-root/.
  5. With --update-profile, injects [root] and [payload.adt] root_match_volume_uuid
     into the OS profile.toml in the build checkout if absent.

Once [root] and scripts/policies/<profile>/{OS,SystemOS} are committed, subsequent
runs skip signing (and with --build-tables only compute <window>.vroot tables
verified against the committed headers).
"""
import argparse
import hashlib
import json
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
import uuid
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BLOCK = 4096
CHUNK = 8 << 20


def hdiutil_attach_plist(dmg: Path) -> tuple[str, list[str]]:
    out = subprocess.check_output(
        ['hdiutil', 'attach', '-plist', '-nomount', '-readonly', '-noverify', '-noautofsck', str(dmg)]
    )
    info = plistlib.loads(out)
    entities = info.get('system-entities', [])
    devs = [e['dev-entry'] for e in entities if isinstance(e, dict) and e.get('dev-entry')]
    whole = None
    for dev in devs:
        if re.fullmatch(r'/dev/disk\d+', dev):
            whole = dev
            break
    if not whole:
        raise SystemExit(f'{dmg}: could not determine whole-disk device from hdiutil attach: {devs}')
    return whole, devs


def detect_apfs_volume_uuid(devs: list[str], label: str) -> str:
    names = {Path(d).name for d in devs}
    apfs_out = subprocess.check_output(['diskutil', 'apfs', 'list', '-plist'])
    apfs = plistlib.loads(apfs_out)
    matched_volumes = []
    for container in apfs.get('Containers', []):
        ref = container.get('ContainerReference', '')
        stores = {s.get('DeviceIdentifier', '') for s in container.get('PhysicalStores', [])}
        if ref in names or (stores & names):
            for vol in container.get('Volumes', []):
                vol_uuid = vol.get('APFSVolumeUUID') or vol.get('VolumeUUID')
                if vol_uuid:
                    matched_volumes.append((vol.get('Roles') or [], vol.get('Name', ''), str(uuid.UUID(vol_uuid)).upper()))
    if matched_volumes:
        print(f'{label}: APFS volumes detected: {matched_volumes}')
        if len(matched_volumes) == 1:
            return matched_volumes[0][2]
        for roles, name, vol_uuid in matched_volumes:
            if any(r in ('System', 'OS') for r in roles):
                return vol_uuid
        for roles, name, vol_uuid in matched_volumes:
            if not any(r in ('VM', 'Preboot', 'Recovery') for r in roles):
                return vol_uuid
        return matched_volumes[0][2]

    # Fallback: query diskutil info on each attached device/slice.
    for dev in reversed(devs):
        res = subprocess.run(['diskutil', 'info', '-plist', dev], capture_output=True)
        if res.returncode != 0:
            continue
        info = plistlib.loads(res.stdout)
        vol_uuid = info.get('APFSVolumeUUID') or info.get('VolumeUUID')
        if vol_uuid:
            return str(uuid.UUID(vol_uuid)).upper()
    raise SystemExit(f'{label}: could not determine APFS volume UUID from attached devices {devs}')


def dump_raw_disk(whole_disk: str, size: int, destination: Path) -> str:
    raw_dev = whole_disk.replace('/dev/disk', '/dev/rdisk')
    digest = hashlib.sha256()
    done = 0
    destination.parent.mkdir(parents=True, exist_ok=True)
    with open(raw_dev, 'rb', buffering=0) as src, destination.open('wb') as dst:
        while done < size:
            want = min(CHUNK, size - done)
            data = src.read(want)
            if len(data) != want:
                raise SystemExit(f'{raw_dev}: short read at {done} (got {len(data)}, expected {want})')
            digest.update(data)
            dst.write(data)
            done += want
    return digest.hexdigest()


def build_verified_tables(windows, source, userdata_mod, policies_dir: Path, out_dir: Path):
    tables = {}
    for window in windows:
        name, component = window['name'], window['component']
        header = (policies_dir / name / 'manifest.header.bin').read_bytes()
        magic, version, header_bytes, block_bytes, _flags = struct.unpack_from('<8s4I', header, 0)
        image_bytes, block_count = struct.unpack_from('<2Q', header, 24)
        image_sha, table_sha = header[56:88], header[88:120]
        if magic != b'VROOT01\x00' or version != 1 or header_bytes != 160 or block_bytes != BLOCK:
            raise SystemExit(f'{name}: unexpected policy header format')
        dmg = source.disk_image(component)
        aea = dmg.with_suffix(dmg.suffix + '.aea')
        if aea.is_file() and aea.with_suffix(aea.suffix + '.json').is_file():
            aea.unlink()
        size = userdata_mod.image_size(dmg)
        if size != image_bytes:
            raise SystemExit(f'{name}: decrypted image is {size} bytes, signed header commits to {image_bytes}')
        image_hash, table_hash = hashlib.sha256(), hashlib.sha256()
        count = 0
        table = out_dir / f'{name}.vroot'
        with table.open('wb') as stream:
            for chunk in userdata_mod.disk_blocks(dmg, size):
                image_hash.update(chunk)
                for at in range(0, len(chunk), BLOCK):
                    digest = hashlib.sha256(chunk[at:at + BLOCK]).digest()
                    table_hash.update(digest)
                    stream.write(digest)
                    count += 1
        if count != block_count or image_hash.digest() != image_sha or table_hash.digest() != table_sha:
            table.unlink(missing_ok=True)
            raise SystemExit(f'{name}: hash table verification failed against signed header')
        print(f'{name}: verified {count} blocks -> {table} ({table.stat().st_size} bytes)')
        tables[name] = str(table.resolve())
    return tables


def inject_profile_root(profile_path: Path, results: dict):
    text = profile_path.read_text()
    parsed = tomllib.loads(text)
    if parsed.get('root'):
        print(f'{profile_path}: [root] already present; leaving untouched')
        return
    os_info = results['OS']
    if 'root_match_volume_uuid' not in parsed.get('payload', {}).get('adt', {}):
        marker = '[payload.adt]'
        idx = text.find(marker)
        if idx == -1:
            text += f'\n[payload.adt]\nroot_match_volume_uuid = "{os_info["volume_uuid"]}"\n'
        else:
            line_end = text.find('\n', idx)
            if line_end == -1:
                line_end = len(text)
            insert = f'\nroot_match_volume_uuid = "{os_info["volume_uuid"]}"'
            text = text[:line_end] + insert + text[line_end:]
    root_lines = ['\n[root]']
    for name, prefix in (('OS', 'os'), ('SystemOS', 'systemos'), ('App', 'app')):
        if name in results:
            root_lines.append(f'{prefix}_volume_uuid = "{results[name]["volume_uuid"]}"')
            root_lines.append(f'{prefix}_image_sha256 = "{results[name]["image_sha256"]}"')
    text = text.rstrip() + '\n' + '\n'.join(root_lines) + '\n'
    # Validate generated TOML before writing.
    tomllib.loads(text)
    profile_path.write_text(text)
    print(f'updated {profile_path} with [root] and root_match_volume_uuid')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--os', help='OS profile (default: board.toml os_profile)')
    parser.add_argument('--raw-dir', type=Path, help='Scratch directory for temporary raw disk images')
    parser.add_argument('--update-profile', action='store_true',
                        help='Inject [root] and root_match_volume_uuid into UniXNU OS profile.toml if missing')
    parser.add_argument('--build-tables', action='store_true',
                        help='Ensure <work>/fuxi-root/<window>.vroot tables exist even when policies are shipped')
    parser.add_argument('--keep-dmg', action='store_true',
                        help='Keep decrypted .dmg files in out/ipsw cache (needed when building userdata image)')
    parser.add_argument('--force', action='store_true',
                        help='Re-sign policies even when scripts/policies/<profile> already ships headers')
    args = parser.parse_args()

    board = tomllib.loads((ROOT / 'board.toml').read_text())
    unixnu = (ROOT / board['package']['unixnu']).resolve()
    profile_arg = args.os or board['board']['os_profile']

    sys.path.insert(0, str(unixnu / 'scripts'))
    from unixnu import userdata
    from unixnu.cli import parser as cli_parser
    from unixnu.config import Context
    from unixnu.ipsw import Ipsw
    from unixnu.util import Error

    cli = cli_parser().parse_args(['build', 'kernel', '--os', profile_arg, '-D', str(ROOT)])
    ctx = Context(cli)
    resolved = ctx.board['board']['os_profile']
    profile_path = ctx.profile_roots['os'] / 'profile.toml'
    out_dir = ctx.work / 'fuxi-root'
    out_dir.mkdir(parents=True, exist_ok=True)
    shipped_dir = ROOT / 'scripts' / 'policies' / resolved

    windows_spec = ctx.board.get('userdata', {}).get('windows', [])
    if not windows_spec:
        raise SystemExit('the merged board defines no [userdata] windows')

    have_profile_root = bool(ctx.board.get('root', {}).get('os_image_sha256') and
                             ctx.board.get('root', {}).get('os_volume_uuid'))
    have_shipped = all((shipped_dir / w['name'] / 'manifest.header.bin').is_file()
                       for w in windows_spec if not w.get('optional'))

    if have_profile_root and have_shipped and not args.force:
        print(f'root policies for {resolved} are already pinned and shipped')
        if args.build_tables:
            source = Ipsw(ctx)
            active = []
            for w in windows_spec:
                try:
                    source.member(w['component'])
                    active.append(w)
                except Error:
                    if not w.get('optional'):
                        raise
            build_verified_tables(active, source, userdata, shipped_dir, out_dir)
        return

    source = Ipsw(ctx)
    active = []
    for w in windows_spec:
        try:
            source.member(w['component'])
            active.append(w)
        except Error:
            if not w.get('optional'):
                raise
            print(f'skipping optional window {w["name"]}: {w["component"]} absent from IPSW')

    ctx.tree.mkdir(parents=True, exist_ok=True)
    policies_out = out_dir / 'policies' / resolved
    policies_out.mkdir(parents=True, exist_ok=True)

    raw_base = args.raw_dir or Path(tempfile.mkdtemp(prefix='fuxi-raw-root-'))
    raw_base.mkdir(parents=True, exist_ok=True)

    results = {}
    anchors = set()
    for window in active:
        name, component = window['name'], window['component']
        dmg = source.disk_image(component)
        # Drop the encrypted .aea archive once decrypted .dmg + json metadata exist.
        aea = dmg.with_suffix(dmg.suffix + '.aea')
        if aea.is_file() and aea.with_suffix(aea.suffix + '.json').is_file():
            aea.unlink()
        size = userdata.image_size(dmg)
        whole, devs = hdiutil_attach_plist(dmg)
        raw_path = raw_base / f'{name}.raw'
        try:
            vol_uuid = detect_apfs_volume_uuid(devs, name)
            print(f'{name}: streaming {size} raw bytes ({size / (1 << 30):.2f} GiB), volume UUID {vol_uuid}')
            image_sha = dump_raw_disk(whole, size, raw_path)
        finally:
            subprocess.run(['hdiutil', 'detach', whole], capture_output=True)

        subprocess.run(
            [sys.executable, str(unixnu / 'scripts/make-root-policies.py'),
             '--tree', str(ctx.tree),
             '--output', str(policies_out),
             '--window', f'{name}={raw_path}:{vol_uuid}'],
            check=True,
        )
        raw_path.unlink(missing_ok=True)
        if not args.keep_dmg and dmg.is_file():
            dmg.unlink()

        work_dir = ctx.tree / f'build/verified-root-{name}'
        shutil.copyfile(work_dir / 'hashes.bin', out_dir / f'{name}.vroot')
        verification = json.loads((policies_out / name / 'verification.json').read_text())
        if verification['image_sha256'] != image_sha or verification['volume_uuid'] != vol_uuid:
            raise SystemExit(f'{name}: verification.json mismatch after signing')
        key_bytes = (policies_out / name / 'trusted-key.bin').read_bytes()
        if len(key_bytes) != 395:
            raise SystemExit(f'{name}: unexpected trusted-key.bin size {len(key_bytes)}')
        anchors.add(hashlib.sha256(key_bytes).hexdigest())
        results[name] = {
            'component': component,
            'image_bytes': size,
            'image_sha256': image_sha,
            'volume_uuid': vol_uuid,
            'trusted_key_sha256': verification['trusted_key_sha256'],
            'blocks_verified': verification['blocks_verified'],
        }

    if len(anchors) != 1:
        raise SystemExit(f'windows were not signed with one shared owner anchor: {anchors}')

    (out_dir / 'root-metadata.json').write_text(json.dumps(results, indent=2) + '\n')
    snippet_lines = [
        f'# Generated for {resolved}; copy into UniXNU/profiles/os/{resolved}/profile.toml',
        '[root]',
    ]
    for name, prefix in (('OS', 'os'), ('SystemOS', 'systemos'), ('App', 'app')):
        if name in results:
            snippet_lines.append(f'{prefix}_volume_uuid = "{results[name]["volume_uuid"]}"')
            snippet_lines.append(f'{prefix}_image_sha256 = "{results[name]["image_sha256"]}"')
    snippet_lines += [
        '',
        '[payload.adt]',
        f'root_match_volume_uuid = "{results["OS"]["volume_uuid"]}"',
    ]
    (out_dir / 'root-profile-snippet.toml').write_text('\n'.join(snippet_lines) + '\n')
    print('\n'.join(snippet_lines))

    if args.update_profile:
        inject_profile_root(profile_path, results)


if __name__ == '__main__':
    main()
