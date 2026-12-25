#!/usr/bin/env python3
"""Create or reuse a packed APFS Data seed (DBRDISK1) for fuxi from the IPSW OS image.

Supports both small volatile RAM seeds (--mib <= 2048) and large persistent UFS Data seeds
(--gib 3..1024, grown via UniXNU/scripts/seed-data-grow.py so only nonzero 4 KiB pages are
packed). With --reuse, an existing cached seed at --output is preserved byte-for-byte so its
seedHash and APFS volume UUID stay stable across kernel rebuilds.
"""
import argparse
import hashlib
import json
import os
import plistlib
import re
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def merge(mount: Path, home: str, name: str, values: dict) -> None:
    path = mount / home / 'Library/Preferences' / (name + '.plist')
    path.parent.mkdir(parents=True, exist_ok=True)
    content = plistlib.loads(path.read_bytes()) if path.is_file() else {}
    content.update(values)
    path.write_bytes(plistlib.dumps(content, fmt=plistlib.FMT_BINARY))
    path.chmod(0o644)


def attach_os_readonly(image: Path, mount: Path) -> tuple[str, Path]:
    mount.mkdir(parents=True, exist_ok=True)
    attached = plistlib.loads(subprocess.check_output([
        'hdiutil', 'attach', '-readonly', '-nobrowse', '-noverify', '-noautofsck',
        '-mountpoint', str(mount), '-plist', str(image),
    ]))
    entities = attached.get('system-entities', [])
    whole = next((e['dev-entry'] for e in entities if re.fullmatch(r'/dev/disk\d+', e.get('dev-entry', ''))), None)
    if not whole and entities:
        whole = entities[0]['dev-entry']
    if not whole:
        raise SystemExit(f'{image}: hdiutil attach returned no device: {entities}')
    actual_mount = mount
    if not (actual_mount / 'sbin/launchd').is_file():
        for entry in entities:
            mp = entry.get('mount-point')
            if mp and (Path(mp) / 'sbin/launchd').is_file():
                actual_mount = Path(mp)
                break
    if not (actual_mount / 'sbin/launchd').is_file() or not (actual_mount / 'private/var').is_dir():
        subprocess.run(['hdiutil', 'detach', whole], capture_output=True)
        raise SystemExit(f'{image}: mounted volume at {actual_mount} is not an IPSW OS volume')
    return whole, actual_mount


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--os', required=True, help='OS profile name (e.g. ios-27.0.1-24A446-v57ap)')
    parser.add_argument('--output', type=Path, required=True, help='Destination packed DBRDISK1 .dbr file')
    parser.add_argument('--report', type=Path, help='Optional JSON report output path')
    parser.add_argument('--mib', type=int, help='Logical APFS Data volume size in MiB (64..2048 for volatile RAM)')
    parser.add_argument('--gib', type=int, help='Logical APFS Data volume size in GiB (3..1024 for persistent UFS store)')
    parser.add_argument('--reuse', action='store_true', help='Reuse existing --output seed if already present (preserves seedHash and UUID)')
    parser.add_argument('--skip-setup', action='store_true', help='Pre-seed preferences to skip Setup Assistant')
    parser.add_argument('--update-defconfig', type=Path, help='Update CONFIG_XNU_OWNER_DATA_VOLUME_UUID in this defconfig')
    parser.add_argument('--keep-dmg', action='store_true', help='Keep downloaded OS DMG after creating seed')
    args = parser.parse_args()

    if args.mib is not None and args.gib is not None:
        parser.error('specify at most one of --mib and --gib')
    if args.mib is None and args.gib is None:
        args.mib = 512
    if args.mib is not None and not 64 <= args.mib <= 2048:
        parser.error('--mib must be in 64..2048 for volatile NativeRamBlock mode')
    if args.gib is not None and not 3 <= args.gib <= 1024:
        parser.error('--gib must be in 3..1024 for persistent UFS mode')

    unixnu = (ROOT / '../UniXNU').resolve()
    sys.path.insert(0, str(unixnu / 'scripts'))
    sys.path.insert(0, str(unixnu / 'drivers/DarwinBoot/Test'))
    from unixnu.cli import parser as cli_parser
    from unixnu.config import Context
    from unixnu.ipsw import Ipsw
    from unixnu.runtime import seed_uuid
    import packed_ramdisk

    cli = cli_parser().parse_args(['build', 'kernel', '--os', args.os, '-D', str(ROOT)])
    ctx = Context(cli)
    resolved = ctx.board['board']['os_profile']
    build = ctx.board.get('ipsw', {}).get('build', '')
    if not build:
        raise SystemExit(f'OS profile {resolved} has no [ipsw] build')

    reused = False
    if args.reuse and args.output.is_file():
        blob = args.output.read_bytes()
        logical, _ = packed_ramdisk.regions(blob)
        expected = args.gib * (1024 ** 3) if args.gib is not None else args.mib * (1024 ** 2)
        if logical != expected:
            raise SystemExit(
                f'Cached Data seed {args.output} has logical size {logical} B, expected {expected} B; '
                'bump cache key or remove the stale seed'
            )
        meta = {
            'bytes': logical,
            'encoded_bytes': len(blob),
            'encoded_sha256': hashlib.sha256(blob).hexdigest(),
            'sha256': '',
        }
        reused = True
    else:
        source = Ipsw(ctx)
        os_dmg = source.disk_image('OS')
        aea = os_dmg.with_suffix(os_dmg.suffix + '.aea')
        if aea.is_file() and aea.with_suffix(aea.suffix + '.json').is_file():
            aea.unlink()

        create_mib = 64 if args.gib is not None else args.mib
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='fuxi-data-seed-', dir=args.output.parent) as td:
            work = Path(td)
            os_dev, os_mount = attach_os_readonly(os_dmg, work / 'os-mount')
            try:
                raw = work / 'seed.cdr'
                subprocess.run([
                    'hdiutil', 'create', '-size', f'{create_mib}m', '-layout', 'NONE',
                    '-fs', 'APFS', '-volname', 'Data', '-type', 'UDTO', str(raw),
                ], check=True)
                data_mount = work / 'data-mount'
                data_mount.mkdir()
                attached = plistlib.loads(subprocess.check_output([
                    'hdiutil', 'attach', '-nobrowse', '-owners', 'off',
                    '-mountpoint', str(data_mount), '-plist', str(raw),
                ]))
                data_dev = attached['system-entities'][0]['dev-entry']
                try:
                    var_src = os_mount / 'private/var'
                    for current, dirs, files in os.walk(var_src, followlinks=False):
                        dirs[:] = [name for name in dirs if name != 'staged_system_apps']
                        dest = data_mount / Path(current).relative_to(var_src)
                        dest.mkdir(exist_ok=True)
                        dest.chmod(stat.S_IMODE(Path(current).stat().st_mode))
                        for name in list(dirs) + files:
                            src, dst = Path(current) / name, dest / name
                            if src.is_symlink():
                                dst.symlink_to(os.readlink(src))
                                if name in dirs:
                                    dirs.remove(name)
                            elif src.is_file():
                                shutil.copy2(src, dst)
                    for name in (
                        'keybags', 'keybags/backup', 'mobile/tmp', 'tmp', 'run', 'vm',
                        'wireless', 'wireless/baseband_data', 'wireless/Library',
                        'containers/Bundle', 'containers/Data/InternalDaemon',
                        'containers/Data/System', 'containers/Shared/SystemGroup',
                        'containers/Temp',
                        'mobile/Containers/Data/Application',
                        'mobile/Containers/Data/InternalDaemon',
                        'mobile/Containers/Data/PluginKitPlugin',
                        'mobile/Containers/Shared/AppGroup',
                        'mobile/Containers/Temp',
                    ):
                        (data_mount / name).mkdir(parents=True, exist_ok=True)
                    (data_mount / 'tmp').chmod(0o1777)
                    (data_mount / 'vm').chmod(0o755)
                    if args.skip_setup:
                        merge(data_mount, 'mobile', 'com.apple.purplebuddy', dict(
                            SetupDone=True, SetupFinishedAllSteps=True, SetupVersion=11, daemonizeNeedsToRun=False))
                        merge(data_mount, 'mobile', 'com.apple.purplebuddy.notbackedup', {name: False for name in (
                            'ShouldRunDiagnosticsMiniBuddy', 'ShouldRunHSA2MiniBuddy', 'ShouldRunKeychainSyncMiniBuddy',
                            'ShouldRunMesaMiniBuddy', 'ShouldRunPaymentMiniBuddy', 'ShouldRunStandardMiniBuddy',
                            'SilentICDPUpgrade')})
                        merge(data_mount, 'mobile', 'com.apple.managedconfiguration.notbackedup', dict(
                            LockdownActivationIndicatesCloudConfigurationAvailable=False))
                        merge(data_mount, 'mobile', 'com.apple.springboard', dict(
                            BKNoWatchdogs=True, FBLaunchWatchdogExceptions={'com.apple.purplebuddy': 100.0},
                            MCForceShowCloudConfigurationUI=False))
                        merge(data_mount, 'mobile', 'com.apple.migration', dict(
                            LastSystemVersion=build,
                            DMUserDataDisposition=dict(SyntheticDidUpgrade=False, buildVersion=build)))
                    for home in ('root', 'mobile'):
                        for name in ('backboardd', '.GlobalPreferences'):
                            merge(data_mount, home, name, dict(
                                CAEnableDeepFramebuffer=False,
                                CAEnableFramebufferCompression=False,
                                CAEnableIOSurfaceCompression=False))
                finally:
                    subprocess.run(['hdiutil', 'detach', data_dev], check=True)
            finally:
                subprocess.run(['hdiutil', 'detach', os_dev], check=True)

            if args.gib is not None:
                base = work / 'base.dbr'
                packed_ramdisk.pack(raw, base)
                candidate = work / 'data.dbr'
                grow_out = subprocess.check_output([
                    sys.executable, str(unixnu / 'scripts/seed-data-grow.py'),
                    '--gib', str(args.gib), str(base), str(candidate),
                ], text=True)
                # seed-data-grow.py prints status lines followed by a JSON report.
                json_start = grow_out.rfind('{')
                meta = json.loads(grow_out[json_start:]) if json_start >= 0 else {}
                blob = candidate.read_bytes()
                meta.setdefault('bytes', args.gib * (1024 ** 3))
                meta.setdefault('encoded_bytes', len(blob))
                meta.setdefault('encoded_sha256', hashlib.sha256(blob).hexdigest())
                meta.setdefault('sha256', '')
                candidate.replace(args.output)
            else:
                candidate = work / 'data.dbr'
                meta = packed_ramdisk.pack(raw, candidate)
                candidate.replace(args.output)

        if not args.keep_dmg and os_dmg.is_file():
            os_dmg.unlink()

    vol_uuid = seed_uuid(unixnu, args.output)
    if args.update_defconfig:
        text = args.update_defconfig.read_text()
        updated, count = re.subn(
            r'^CONFIG_XNU_OWNER_DATA_VOLUME_UUID=.*$',
            f'CONFIG_XNU_OWNER_DATA_VOLUME_UUID="{vol_uuid}"',
            text,
            flags=re.M,
        )
        if count != 1:
            raise SystemExit(f'{args.update_defconfig}: expected exactly one CONFIG_XNU_OWNER_DATA_VOLUME_UUID line')
        args.update_defconfig.write_text(updated)

    result = {
        'output': str(args.output),
        'reused': reused,
        'logical_bytes': meta['bytes'],
        'encoded_bytes': meta['encoded_bytes'],
        'encoded_sha256': meta['encoded_sha256'],
        'logical_sha256': meta.get('sha256', ''),
        'volume_uuid': vol_uuid,
        'build': build,
        'skip_setup': bool(args.skip_setup),
    }
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
