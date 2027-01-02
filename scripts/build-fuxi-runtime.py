#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build reproducible runtime inputs (195 GiB Data seed, unified NGPUADD2 addon, 16 KiB owner trust cache)
for Xiaomi 13 (fuxi) on V57AP iOS 27.0.1 (24A446).

Invoked by unixnu.runtime with --request <request.json>:
  - Persistent 195 GiB APFS Data seed (DBRDISK1) with --skip-setup (skips OOBE/Setup Assistant)
  - NativeAdrenoMetal.bundle from UniXNU/NativeMetal (--target ios27 --pagesize 16384, opt-in --ios-air-cache)
  - AppleAuthStore (libunixnu_apple_auth_store.dylib + unixnu-anisetted + unixnu-nacd + optional unixnu-sapd)
  - QcomCellularAgent (fuxi-cellular LaunchDaemon for SDX70 CommCenter pdp_ip0 networking)
  - Debug SSH (Dropbear SSH server + fuxi-sh diagnostic/live-log shell)
  - Ath12kWifi userspace (unixnu-wpa_supplicant + fuxi-logdump + WCN7850 firmware)
  - QcaBluetooth userspace (BlueTool + bluetoothd + QcaBTType0.dylib + WCN7850 BT firmware)
  - QcomIris VPU firmware (vpu30_4v.mbn) + Titan 780 ICP firmware (CAMERA_ICP.mbn) + QcomQshSensors pack (sensors/pack.bin)
  - CMCapture capability overlays + libunixnu_camera_caps.dylib (the same capabilities for the camera interface)
  - V57AP AppSync (UniXNUAppSync.dylib + libunixnu-ldid.dylib + installd/helper/SpringBoard)
  - Merged 16 KiB-signed OS xpc/launchd.plist + owner-trust.bundle
"""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import tomllib
import zlib

ROOT = Path(__file__).resolve().parents[1]


def unixnu_checkout_root() -> Path:
    for cand in (ROOT, *ROOT.parents):
        if (cand / 'unixnu').is_file():
            return cand
    return ROOT


def resolve_device_tool(device: Path, raw: str) -> Path:
    if raw.startswith('device:'):
        raw = raw[len('device:'):]
    p = Path(raw)
    return p if p.is_absolute() else device / p


def run(*command, **kwargs):
    subprocess.run([str(part) for part in command], check=True, **kwargs)


def script(name, *args, **kwargs):
    run(sys.executable, ROOT / 'scripts' / name, *args, **kwargs)


def resolve_pagesize(request=None):
    raw = (request.get('page_size') if isinstance(request, dict) else None) or os.environ.get('UNIXNU_PAGE_SIZE', '16384')
    size = int(raw)
    if size not in (4096, 16384):
        raise ValueError(f'page_size must be 4096 or 16384, got {raw!r}')
    return size


@contextlib.contextmanager
def os_mount(image, work):
    info = plistlib.loads(subprocess.check_output(['hdiutil', 'info', '-plist']))
    for entry in info.get('images', []):
        if Path(entry.get('image-path', '')).resolve() != Path(image).resolve():
            continue
        if entry.get('writeable', True):
            raise SystemExit('The IPSW OS image is already attached writable; require an unchanged read-only input')
        mounts = [
            Path(item['mount-point'])
            for item in entry.get('system-entities', [])
            if item.get('mount-point') and (Path(item['mount-point']) / 'sbin/launchd').is_file()
        ]
        if len(mounts) == 1:
            yield mounts[0]
            return
    mount = work / 'os-mount'
    mount.mkdir(parents=True, exist_ok=True)
    last_exc = None
    attached = None
    for attempt in range(1, 6):
        try:
            attached = plistlib.loads(subprocess.check_output([
                'hdiutil', 'attach', '-readonly', '-nobrowse', '-noverify', '-noautofsck',
                '-mountpoint', str(mount), '-plist', str(image),
            ], stderr=subprocess.STDOUT))
            break
        except subprocess.CalledProcessError as exc:
            last_exc = exc
            out_txt = exc.output.decode('utf-8', 'replace') if isinstance(exc.output, bytes) else str(exc.output)
            if attempt == 5 or ('busy' not in out_txt.lower() and 'temporarily unavailable' not in out_txt.lower()):
                raise SystemExit(f'hdiutil attach failed (attempt {attempt}): {out_txt}') from exc
            time.sleep(attempt)
    if attached is None:
        raise last_exc
    entities = attached.get('system-entities', [])
    device = next((e['dev-entry'] for e in entities if re.fullmatch(r'/dev/disk\d+', e.get('dev-entry', ''))),
                  entities[0]['dev-entry'])
    actual = mount
    if not (actual / 'sbin/launchd').is_file():
        for item in entities:
            mp = item.get('mount-point')
            if mp and (Path(mp) / 'sbin/launchd').is_file():
                actual = Path(mp)
                break
    try:
        yield actual
    finally:
        run('hdiutil', 'detach', device)


def bundle_cdhash(path, options=()):
    detail = subprocess.run(
        ['codesign', '--display', '--verbose=4', *options, str(path)],
        check=True, capture_output=True, text=True,
    ).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'no CDHash for {path}')
    return match[1]


def verified_cdhash(path, detached=None):
    options = ['--detached', str(detached)] if detached else []
    run('codesign', '--verify', '--strict', *options, path)
    return bundle_cdhash(path, options)


def addon_hashes(path, work, system_executables=None):
    data = path.read_bytes()
    if data[:8] != b'NGPUADD2' or len(data) < 24 or struct.unpack_from('<Q', data, 16)[0] != len(data):
        raise SystemExit('invalid NGPUADD2 addon')
    at, executables, system = 24, [], []
    for _ in range(struct.unpack_from('<I', data, 8)[0]):
        length, mode, size, packed = struct.unpack_from('<IIQQ', data, at)
        at += 24
        name = data[at:at + length - 1].decode()
        if not 1 < length <= 160 or name.startswith('/') or '..' in Path(name).parts:
            raise SystemExit(f'invalid addon path: {name}')
        at += (length + 7) & ~7
        body = zlib.decompress(data[at:at + packed])
        at += (packed + 7) & ~7
        if len(body) != size:
            raise SystemExit(f'invalid addon entry size: {name}')
        output = work / name
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_bytes(body)
        output.chmod(mode & 0o777)
        if body[:4] in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe', b'\xca\xfe\xba\xbf'):
            unchanged = (system_executables or {}).get(name)
            if unchanged and hashlib.sha256(body).hexdigest() != unchanged:
                raise ValueError('original system executable changed in addon: ' + name)
            (system if unchanged else executables).append(output)
    if at != len(data) or not executables:
        raise SystemExit('invalid addon length or no executables')
    hashes = [verified_cdhash(executable) for executable in executables]
    hashes += [bundle_cdhash(executable) for executable in system]
    cache = work / 'xpc/launchd.plist'
    if cache.is_file():
        signature = cache.with_suffix('.plist.sig')
        if not signature.is_file():
            raise SystemExit('owner launchd cache requires its detached signature')
        hashes.append(verified_cdhash(cache, signature))
    return sorted(set(hashes))


def merge_launchd_cache(source, daemons, destination, job_environment=None, job_overrides=None):
    original = plistlib.loads(source.read_bytes())
    merged = plistlib.loads(source.read_bytes())
    jobs = merged['LaunchDaemons']
    added = []
    for path in sorted(daemons.glob('*.plist')):
        job = plistlib.loads(path.read_bytes())
        if not job['Label'].startswith('org.unixnu.'):
            raise ValueError('owner service label required: ' + str(path))
        key = '/System/Library/LaunchDaemons/' + path.name
        if key in jobs:
            raise ValueError('OS launchd cache already owns ' + key)
        jobs[key] = job
        added.append(key)
    if not added and not job_environment and not job_overrides:
        raise ValueError('no owner launchd jobs or selected OS job changes')
    for label, environment in (job_environment or {}).items():
        matches = [jobs[key] for key, job in original['LaunchDaemons'].items() if job.get('Label') == label]
        if len(matches) != 1:
            raise ValueError(f'expected one OS launchd job for {label}, found {len(matches)}')
        matches[0].setdefault('EnvironmentVariables', {}).update(environment)
    fields = {'UserName': str, 'EnableTransactions': bool, 'EnablePressuredExit': bool, 'ThrottleInterval': int}
    for label, changes in (job_overrides or {}).items():
        matches = [jobs[key] for key, job in original['LaunchDaemons'].items() if job.get('Label') == label]
        if len(matches) != 1:
            raise ValueError(f'expected one OS launchd job for {label}, found {len(matches)}')
        if not changes or not isinstance(changes, dict) or not set(changes) <= fields.keys():
            raise ValueError('unsupported OS launchd job override: ' + label)
        matches[0].update(changes)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(plistlib.dumps(merged, fmt=plistlib.FMT_XML, sort_keys=False))
    run('plutil', '-convert', 'binary1', destination)
    assert plistlib.loads(destination.read_bytes()) == merged
    return dict(
        source_sha256=hashlib.sha256(source.read_bytes()).hexdigest(),
        output_sha256=hashlib.sha256(destination.read_bytes()).hexdigest(),
        original_jobs=len(original['LaunchDaemons']),
        added_jobs=added,
        serializer='Apple plutil binary1',
    )


def sign_launchd_cache(path, pagesize=16384):
    signature = path.with_suffix('.plist.sig')
    run('codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
        '--digest-algorithm', 'sha256', '--identifier', 'org.unixnu.fuxi.launchd-cache',
        '--detached', signature, path)
    return dict(
        cdhash=verified_cdhash(path, signature),
        detached_signature_sha256=hashlib.sha256(signature.read_bytes()).hexdigest(),
    )


def _find_native_metal_dir(device: Path) -> Path | None:
    nm_raw = os.environ.get('UNIXNU_NATIVEMETAL_DIR') or os.environ.get('NATIVE_METAL_DIR')
    for cand in (
        Path(nm_raw) if nm_raw else None,
        device.parent / 'NativeMetal',
        ROOT / 'drivers/NativeMetal',
        unixnu_checkout_root() / 'drivers/NativeMetal',
    ):
        if cand and cand.is_dir():
            return cand
    return None


def add_recorded_specializations(device: Path, tree: Path = ROOT) -> int:
    """Add the shader specializations recorded on this phone (nm-fc.jsonl of each process's cache) to UniXNU's list, so that the
    build compiles them. A phone without them compiles them during the first camera opening and the first animations."""
    ours = device / 'scripts/data/fuxi-air-fc-manifest.jsonl'
    theirs = tree / 'scripts/data/ios-air-fc-manifest.jsonl'
    if not ours.is_file() or not theirs.is_file():
        return 0
    text = theirs.read_text()
    have = {json.dumps(json.loads(line), sort_keys=True) for line in text.splitlines() if line.strip()}
    new = [line for line in ours.read_text().splitlines()
           if line.strip() and json.dumps(json.loads(line), sort_keys=True) not in have]
    if new:
        theirs.write_text(text.rstrip('\n') + '\n' + '\n'.join(new) + '\n')
    print(f'Shader specializations recorded on the phone: {len(new)} added to {len(have)}', flush=True)
    return len(new)


def build_native_metal(target, pagesize, device, os_root=None):
    add_recorded_specializations(device)
    out_dir = ROOT / f'build/native-metal-plugin-{target}'
    bundle = out_dir / 'NativeAdrenoMetal.bundle'
    args = [
        '--target', target,
        '--out', bundle,
        '--pagesize', str(pagesize),
    ]
    ios_air_cache = os.environ.get('UNIXNU_IOS_AIR_CACHE', '1') == '1'
    if ios_air_cache and os_root is not None:
        args += ['--ios-air-cache', '--os-root', os_root]
    script('build-native-metal-plugin.py', *args)
    # Pack loose .nmir3 shaders into a single read-only NMAIRPK1 air-cache.nmpack file so
    # NGPUADD2 stays well below its 4096-entry limit and avoids per-file VNOP_FSYNC at boot,
    # then re-sign NativeAdrenoMetal.bundle so its CodeResources seal matches air-cache.nmpack.
    air_cache_dir = next(
        (p for p in (bundle / 'air-cache', bundle / 'Contents/Resources/air-cache') if p.is_dir()),
        None,
    )
    if air_cache_dir is not None and any(air_cache_dir.rglob('*.nmir3')):
        nm_dir = _find_native_metal_dir(device)
        pack_tool = nm_dir / 'cpp/air-to-nir/tools/pack_air_cache.py' if nm_dir else None
        if not pack_tool or not pack_tool.is_file():
            raise SystemExit(f'Missing NativeMetal pack_air_cache.py (nm_dir={nm_dir})')
        pack_out = air_cache_dir.parent / 'air-cache.nmpack'
        run(sys.executable, pack_tool, '--stage-dir', air_cache_dir, '--out', pack_out)
        shutil.rmtree(air_cache_dir)
        run('codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
            '--identifier', 'org.blu-sharky.NativeAdrenoMetal', bundle)
        run('codesign', '--verify', '--strict', bundle)
    return out_dir


def build_apple_auth_store(device, work, pagesize):
    auth_dir = device / 'drivers/AppleAuthStore'
    if not (auth_dir / 'scripts/build-compat.py').is_file():
        raise SystemExit(f'Missing drivers/AppleAuthStore submodule at {auth_dir}')
    stage = work / 'apple-auth-store'
    compat_out = stage / 'compat'
    bin_dir = stage / 'bin'
    daemons_dir = stage / 'daemons'
    bin_dir.mkdir(parents=True, exist_ok=True)
    daemons_dir.mkdir(parents=True, exist_ok=True)

    run(sys.executable, auth_dir / 'scripts/build-compat.py',
        '--output', compat_out,
        '--target', 'arm64e-apple-ios27.0',
        '--pagesize', str(pagesize))

    deps_cache = unixnu_checkout_root() / '.cache/apple-auth-deps'
    anisetted_bin = bin_dir / 'unixnu-anisetted'
    run(sys.executable, auth_dir / 'scripts/build-anisetted.py',
        '--cache-dir', deps_cache,
        '--output', anisetted_bin,
        '--target', 'arm64e-apple-ios27.0',
        '--pagesize', str(pagesize),
        '--sign')
    shutil.copy2(auth_dir / 'anisetted/org.unixnu.anisetted.plist',
                 daemons_dir / 'org.unixnu.anisetted.plist')

    nacd_bin = bin_dir / 'unixnu-nacd'
    run(sys.executable, auth_dir / 'nacd/scripts/build-nacd.py',
        '--cache-dir', deps_cache / 'nacd',
        '--unicorn-cache-dir', deps_cache / 'unicorn-ios',
        '--output', nacd_bin,
        '--pagesize', str(pagesize),
        '--sign')
    shutil.copy2(auth_dir / 'nacd/org.unixnu.nacd.plist',
                 daemons_dir / 'org.unixnu.nacd.plist')

    built_bins = ['unixnu-anisetted', 'unixnu-nacd']
    if os.environ.get('UNIXNU_ENABLE_SAPD', '1') == '1':
        sapd_bin = bin_dir / 'unixnu-sapd'
        fp_engines_dir = bin_dir / 'unixnu-fp-engines'
        fp_engines_dir.mkdir(parents=True, exist_ok=True)
        run(sys.executable, auth_dir / 'sapd/scripts/build-sapd.py',
            '--cache-dir', deps_cache / 'unicorn-ios',
            '--output', sapd_bin,
            '--pagesize', str(pagesize),
            '--sign')
        run(sys.executable, auth_dir / 'sapd/scripts/fetch-fp-engines.py',
            '--cache-dir', deps_cache / 'fp-engines',
            '--output', fp_engines_dir)
        run(sys.executable, auth_dir / 'sapd/scripts/fetch-aoskit.py',
            '--cache-dir', deps_cache / 'aoskit',
            '--output', fp_engines_dir)
        shutil.copy2(auth_dir / 'sapd/org.unixnu.sapd.plist',
                     daemons_dir / 'org.unixnu.sapd.plist')
        built_bins.append('unixnu-sapd')

    return {
        'lib_dir': compat_out / 'lib',
        'bin_dir': bin_dir,
        'daemons_dir': daemons_dir,
        'binaries': built_bins,
        'compat': json.loads((compat_out / 'report.json').read_text()),
    }


def build_camera_caps(device, work, pagesize):
    stage = work / 'camera-caps'
    lib_dir = stage / 'lib'
    lib_dir.mkdir(parents=True, exist_ok=True)
    dylib = lib_dir / 'libunixnu_camera_caps.dylib'
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    run('xcrun', 'clang',
        '-target', 'arm64e-apple-ios27.0',
        '-isysroot', sdk,
        '-dynamiclib', '-O2', '-g0', '-fobjc-arc',
        '-Wall', '-Wextra',
        '-Wl,-not_for_dyld_shared_cache',
        '-install_name', '/usr/lib/' + dylib.name,
        str(device / 'package/fuxi-camera-caps.m'),
        '-framework', 'Foundation',
        '-o', str(dylib))
    dylib.chmod(0o755)
    run('codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
        '--digest-algorithm', 'sha256', '--identifier', 'org.unixnu.fuxi.camera-caps', str(dylib))
    return {'lib_dir': lib_dir, 'cdhash': verified_cdhash(dylib)}


def _der_wrap(tag: bytes, body: bytes) -> bytes:
    size = len(body)
    if size < 0x80:
        length = bytes([size])
    else:
        n = (size.bit_length() + 7) // 8
        length = bytes([0x80 | n]) + size.to_bytes(n, 'big')
    return tag + length + body


def _der_private_tag(name: str) -> bytes:
    num = int.from_bytes(name.encode('ascii'), 'big')
    digits = []
    while True:
        digits.insert(0, num & 0x7F)
        num >>= 7
        if not num:
            break
    return bytes([0xFF] + [d | 0x80 for d in digits[:-1]] + digits[-1:])


def _der_int(val: int) -> bytes:
    return _der_wrap(b'\x02', val.to_bytes(val.bit_length() // 8 + 1, 'big'))


def _der_named(name: str, val_der: bytes) -> bytes:
    return _der_wrap(_der_private_tag(name), _der_wrap(b'\x30', _der_wrap(b'\x16', name.encode('ascii')) + val_der))


def build_unsigned_im4m(board_id: int = 0x08, chip_id: int = 0x8150, ecid: int = 1) -> bytes:
    """Unsigned ASN.1 DER IM4M fallback matching V57AP BBUEUR25Loader identity."""
    props = b''.join(
        _der_named(k, _der_int(v))
        for k, v in (('BORD', board_id), ('CEPO', 0), ('CHIP', chip_id), ('ECID', ecid), ('SDOM', 1))
    )
    manifest = _der_named('MANB', _der_wrap(b'\x31', _der_named('MANP', _der_wrap(b'\x31', props))))
    return _der_wrap(
        b'\x30',
        _der_wrap(b'\x16', b'IM4M') + _der_int(0) + _der_wrap(b'\x31', manifest)
        + _der_wrap(b'\x04', b'') + _der_wrap(b'\x30', b''),
    )


def build_cellular_agent(device, work, pagesize, request=None):
    bb_dir = device / 'drivers/QcomSdx70Baseband'
    src = bb_dir / 'userspace/QcomCellularAgent.mm'
    if not src.is_file():
        raise SystemExit(f'Missing {src}')
    stage = work / 'cellular'
    bin_dir = stage / 'bin'
    daemons_dir = stage / 'daemons'
    bbfw_dir = stage / 'bbfw'
    bin_dir.mkdir(parents=True, exist_ok=True)
    daemons_dir.mkdir(parents=True, exist_ok=True)
    bbfw_dir.mkdir(parents=True, exist_ok=True)

    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    binary = bin_dir / 'fuxi-cellular'
    run(
        'xcrun', 'clang++',
        '-target', 'arm64e-apple-ios27.0',
        '-isysroot', sdk,
        '-std=c++17', '-O2', '-g0', '-fobjc-arc',
        '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-deprecated-declarations',
        '-DQCOM_CELLULAR_AGENT_LABEL="org.unixnu.fuxi.cellular"',
        '-DQCOM_CELLULAR_AGENT_PATH="/usr/libexec/fuxi-cellular"',
        '-DQCOM_BBFW_MANIFEST_PATH="/private/var/ngpu/bbfw/manifest.hex"',
        '-DQCOM_BBFW_APTICKET_PATH="/private/var/ngpu/bbfw/apticket.der"',
        '-DQCOM_CELLULAR_LINK_IOKIT=1',
        f'-I{bb_dir / "commcenter"}',
        f'-I{bb_dir / "userspace"}',
        str(src),
        '-lz',
        '-framework', 'Foundation',
        '-framework', 'IOKit',
        '-framework', 'CoreTelephony',
        '-framework', 'SystemConfiguration',
        '-o', str(binary),
    )
    binary.chmod(0o755)
    ent = stage / 'entitlements.plist'
    ent.write_bytes(plistlib.dumps({
        'com.apple.private.security.no-container': True,
        'platform-application': True,
        'com.apple.SystemConfiguration.SCDynamicStore-write-access': True,
        'com.apple.coretelephony.Identity.get': True,
        'com.apple.CommCenter.fine-grained': ['spi', 'phone'],
    }))
    run('codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
        '--digest-algorithm', 'sha256', '--identifier', 'org.unixnu.fuxi.cellular',
        '--entitlements', str(ent), str(binary))
    cdhash = verified_cdhash(binary)

    # Runtime /chosen/boot-manifest-hash is dynamically published by VerifiedRoot
    # (native_owner_publish_boot_manifest) and read directly by fuxi-cellular from
    # IODeviceTree:/chosen; stage apticket.der as offline IM4M fallback and let
    # fuxi-cellular extract the complete 27-entry OS /usr/standalone/update/Mav25.Release.bbfw
    # (staging a slim .bbfw omits qdsp6sw.mbn/bbcfg.mbn/uefi.elf required by BBUEUR25UpdateSource).
    (bbfw_dir / 'apticket.der').write_bytes(build_unsigned_im4m(board_id=0x08, chip_id=0x8150, ecid=1))
    bbfw_meta = None
    print('  cellular: using complete stock OS /usr/standalone/update/Mav25.Release.bbfw (no slim zip staged)')

    plist = {
        'Label': 'org.unixnu.fuxi.cellular',
        'ProgramArguments': ['/usr/libexec/fuxi-cellular'],
        'RunAtLoad': True,
        'KeepAlive': True,
        'ThrottleInterval': 3,
        'UserName': 'root',
        'ProcessType': 'Interactive',
    }
    (daemons_dir / 'org.unixnu.fuxi.cellular.plist').write_bytes(plistlib.dumps(plist))
    return {
        'bin_dir': bin_dir,
        'daemons_dir': daemons_dir,
        'bbfw_dir': bbfw_dir,
        'bbfw_staged': bbfw_meta,
        'manifest_source': 'IODeviceTree:/chosen/boot-manifest-hash',
        'cdhash': cdhash,
        'sha256': hashlib.sha256(binary.read_bytes()).hexdigest(),
    }


def build_debug_ssh(device, work, pagesize):
    stage = work / 'debug-ssh'
    script('build-debug-ssh.py', stage, 'ios27',
           '--device-dir', device,
           '--cache-dir', device / '.cache/dropbear',
           '--pagesize', str(pagesize))
    report = json.loads((stage / 'report.json').read_text())
    etc_dir = stage / 'etc/dropbear'
    return {
        'bin_dir': stage / 'bin',
        'daemons_dir': stage / 'daemons',
        'etc_dir': etc_dir if etc_dir.is_dir() else None,
        'report': report,
    }


_CACHE_SKIP_DIRS = {'.git', 'deps', 'out', 'target', '__pycache__', 'build', '.cache'}


def _hash_path(h, base: Path, path: Path):
    if path.is_file():
        rel = path.relative_to(base).as_posix() if path != base else path.name
        h.update(b'F\0' + rel.encode() + b'\0')
        with path.open('rb') as f:
            for chunk in iter(lambda: f.read(1 << 20), b''):
                h.update(chunk)
        h.update(b'\0')
    elif path.is_dir():
        for root, dirs, files in os.walk(path):
            dirs[:] = sorted(d for d in dirs if d not in _CACHE_SKIP_DIRS)
            root_p = Path(root)
            for name in sorted(files):
                if name.endswith('.pyc'):
                    continue
                fp = root_p / name
                if fp.is_symlink() or not fp.is_file():
                    continue
                rel = fp.relative_to(base).as_posix()
                h.update(b'F\0' + rel.encode() + b'\0')
                with fp.open('rb') as f:
                    for chunk in iter(lambda: f.read(1 << 20), b''):
                        h.update(chunk)
                h.update(b'\0')


def _os_image_identity(os_image: str | None) -> dict | None:
    if not os_image:
        return None
    p = Path(os_image)
    if not p.is_file():
        return {'path': str(p), 'missing': True}
    sidecar = p.with_suffix(p.suffix + '.json')
    if sidecar.is_file():
        try:
            meta = json.loads(sidecar.read_text())
            if meta.get('size') == p.stat().st_size and meta.get('sha256'):
                return {'member': meta.get('member'), 'size': meta['size'], 'sha256': meta['sha256']}
        except Exception:
            pass
    st = p.stat()
    return {'name': p.name, 'size': st.st_size, 'mtime_ns': st.st_mtime_ns}


def _runtime_fingerprint(request: dict, device: Path, tree: Path, pagesize: int, data_gib: int, skip_setup: bool) -> str:
    h = hashlib.sha256()
    spec = {
        'v': 1,
        'target': request.get('target'),
        'build': request.get('build'),
        'page_size': pagesize,
        'gpu_backend': request.get('gpu_backend', 'native'),
        'gpu_addon_enabled': request.get('gpu_addon_enabled', True),
        'apple_auth_compat': request.get('apple_auth_compat', True),
        'cellular': request.get('cellular', True),
        'debug_ssh': request.get('debug_ssh', True),
        'ssh_pubkey_sha256': (
            hashlib.sha256(os.environ.get('UNIXNU_SSH_PUBKEY', '').strip().encode()).hexdigest()
            if os.environ.get('UNIXNU_SSH_PUBKEY', '').strip() else ''
        ),
        'bluetooth_tool': request.get('bluetooth_tool'),
        'bluetooth_target': request.get('bluetooth_target'),
        'bluetooth_component': request.get('bluetooth_component'),
        'wifi_tool': request.get('wifi_tool'),
        'wifi_target': request.get('wifi_target'),
        'wifi_bin_prefix': request.get('wifi_bin_prefix'),
        'appsync': request.get('appsync'),
        'firmware_tools': request.get('firmware_tools', []),
        'trust_modules': [
            (Path(m).name, hashlib.sha256(Path(m).read_bytes()).hexdigest())
            if Path(m).is_file() else (str(m), None)
            for m in request.get('trust_modules', [])
        ],
        'launchd_job_environment': request.get('launchd_job_environment'),
        'data_gib': data_gib,
        'skip_setup': skip_setup,
        'ios_air_cache': os.environ.get('UNIXNU_IOS_AIR_CACHE', '1'),
        'enable_sapd': os.environ.get('UNIXNU_ENABLE_SAPD', '1'),
        'os_image': _os_image_identity(request.get('os_image')),
    }
    h.update(json.dumps(spec, sort_keys=True).encode() + b'\0')

    device_entries = [
        device / 'board.toml',
        device / 'scripts/build-fuxi-runtime.py',
        device / 'scripts/build-debug-ssh.py',
        device / 'scripts/build-wifi-userspace.py',
        device / 'scripts/build-bluetooth-userspace.py',
        device / 'scripts/build-appsync.py',
        device / 'scripts/stage-video-firmware.py',
        device / 'scripts/stage-camera-firmware.py',
        device / 'scripts/stage-cmcapture-v57.py',
        device / 'scripts/ipsw_remote.py',
        device / 'package/fuxi-logdump.m',
        device / 'package/fuxi-sh.m',
        device / 'package/ShaderCacheKeep.h',
        device / 'scripts/data/fuxi-air-fc-manifest.jsonl',
        device / 'package/fuxi-camera-caps.m',
        device / 'drivers/AppleAuthStore',
        device / 'drivers/QcomSdx70Baseband/userspace',
        device / 'drivers/QcomSdx70Baseband/commcenter',
        device / 'drivers/Ath12kWifi/userspace',
        device / 'drivers/Ath12kWifi/tools',
        device / 'drivers/QcaBluetooth',
        device / '.cache/firmware/fuxi/sensors-pack.bin',
    ]
    for entry in device_entries:
        if entry.exists():
            h.update(b'D\0' + entry.relative_to(device).as_posix().encode() + b'\0')
            _hash_path(h, device, entry)

    nm_dir = _find_native_metal_dir(device)
    if nm_dir is not None:
        for name in ('Cargo.lock', 'Cargo.toml', 'objc', 'cpp', 'rust', 'schema'):
            entry = nm_dir / name
            if entry.exists():
                h.update(b'N\0' + name.encode() + b'\0')
                _hash_path(h, nm_dir, entry)

    for rel in (
        'scripts/build-native-metal-plugin.py',
        'scripts/ios_air_specializations.py',
        'scripts/data/ios-air-fc-manifest.jsonl',
        'scripts/data/ios-shader-compiler-inputs.json',
        'scripts/make-gpu-addon.py',
        'scripts/bundle-ipsw-trust.py',
        'scripts/addon-add-dir.py',
        'scripts/trust-append-module.py',
        'scripts/make-data-seed.py',
    ):
        entry = tree / rel
        if entry.is_file():
            h.update(b'T\0' + rel.encode() + b'\0')
            _hash_path(h, tree, entry)
    return h.hexdigest()


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def main():
    global ROOT
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--request', type=Path, required=True)
    request = json.loads(parser.parse_args().request.read_text())

    if request.get('tree'):
        ROOT = Path(request['tree']).resolve()
    device = Path(request['device']).resolve()
    out = Path(request['output']).resolve()
    out.mkdir(parents=True, exist_ok=True)
    seed = Path(request['data_ramdisk'])
    addon = Path(request['gpu_addon']) if request.get('gpu_addon') else None
    trust = Path(request['trust_cache']) if request.get('trust_cache') else None
    want_addon = request.get('gpu_addon_enabled', True)
    pagesize = resolve_pagesize(request)
    os.environ['UNIXNU_PAGE_SIZE'] = str(pagesize)

    data_gib_env = os.environ.get('UNIXNU_DATA_GIB', '').strip()
    data_gib = int(data_gib_env) if data_gib_env else int(request.get('data_gib', 195))
    skip_setup = bool(request.get('skip_setup', True))

    cache_file = out / 'runtime-cache.json'
    cached_addon = out / 'gpuaddon.bin'
    cached_trust = out / 'owner-trust.bundle'
    cached_summary = out / 'gpuaddon.json'
    use_cache = (
        os.environ.get('UNIXNU_DISABLE_RUNTIME_CACHE') != '1'
        and addon is None
        and trust is None
        and want_addon
    )
    fingerprint = _runtime_fingerprint(request, device, ROOT, pagesize, data_gib, skip_setup) if use_cache else None
    if (
        use_cache
        and seed.is_file()
        and cache_file.is_file()
        and cached_addon.is_file()
        and cached_trust.is_file()
        and cached_summary.is_file()
    ):
        try:
            meta = json.loads(cache_file.read_text())
            if (
                meta.get('fingerprint') == fingerprint
                and meta.get('addon_sha256') == _sha256_file(cached_addon)
                and meta.get('trust_sha256') == _sha256_file(cached_trust)
            ):
                (out / 'generated.json').write_text(json.dumps(dict(
                    data_ramdisk=str(seed),
                    gpu_addon=str(cached_addon),
                    trust_cache=str(cached_trust),
                ), indent=2) + '\n')
                print(
                    f'PASS: fuxi runtime cache HIT '
                    f'({cached_addon.stat().st_size} B addon, '
                    f'{meta.get("owner_cdhashes_count", 0)} owner CDHashes, '
                    f'pagesize={pagesize}, fp={fingerprint[:12]})'
                )
                return
        except Exception as exc:
            print(f'NOTE: runtime cache check skipped: {exc}')

    with tempfile.TemporaryDirectory(prefix='fuxi-runtime-', dir=out) as td:
        work = Path(td)
        summary = {'target': request['target'], 'build': request['build'], 'page_size': pagesize, 'gpu_backend': 'native'}
        with os_mount(request['os_image'], work) as shared_mount:
            return _build_with_mount(request, out, work, summary, pagesize, device, seed, data_gib, skip_setup,
                                     addon, want_addon, trust, shared_mount, use_cache, cache_file, fingerprint)


FIRST_START_BUILD = '24A437'


def _build_with_mount(request, out, work, summary, pagesize, device, seed, data_gib, skip_setup,
                      addon, want_addon, trust, shared_mount, use_cache, cache_file, fingerprint):
        # 1. Data seed (195 GiB persistent APFS, --skip-setup) + NativeMetal bundle.
        if not seed.is_file() or (addon is None and want_addon):
            mount = shared_mount
            if True:
                if not seed.is_file():
                    if not request['init_data']:
                        raise SystemExit('refuse to generate Data without --init-data')
                    # An older build here makes the first start run the iOS migration, which installs the system apps in Data.
                    script('make-data-seed.py', mount, seed, '--gib', str(data_gib),
                           '--build', FIRST_START_BUILD,
                           *(['--skip-setup'] if skip_setup else []))
                    summary['data_seed_created'] = True
                    summary['data_gib'] = data_gib
                    summary['skip_setup'] = skip_setup
                if addon is None and want_addon:
                    if (request.get('gpu_backend') or 'native') != 'native':
                        raise SystemExit('fuxi supports NativeMetal only (gpu_backend = "native")')
                    plugin = build_native_metal(request['target'], pagesize=pagesize, device=device, os_root=mount)
                    candidate = work / 'gpuaddon.bin'
                    script('make-gpu-addon.py', '--publish', '--no-daemon', candidate,
                           env=dict(os.environ, ADRENO_PLUGIN_DIR=str(plugin)))
                    addon = out / 'gpuaddon.bin'
                    candidate.replace(addon)

        # 2. Bluetooth userspace + firmware.
        bluetooth_report = None
        if request.get('bluetooth_tool') and addon is not None:
            bluetooth = work / 'bluetooth'
            mount = shared_mount
            if True:
                component = request.get('bluetooth_component') or str(device / 'drivers/QcaBluetooth')
                run(sys.executable, resolve_device_tool(device, request['bluetooth_tool']),
                    bluetooth, request['bluetooth_target'],
                    '--unixnu', ROOT,
                    '--os-root', mount,
                    '--component', component,
                    '--pagesize', str(pagesize))
            bluetooth_report = json.loads((bluetooth / 'report.json').read_text())
            directories = []
            for prefix, relative in bluetooth_report['directories'].items():
                directories += [prefix, bluetooth / relative]
            candidate = work / 'bluetooth-addon.bin'
            script('addon-add-dir.py', addon, candidate, *directories)
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            (out / 'bluetooth-service.json').write_bytes((bluetooth / 'report.json').read_bytes())
            summary['bluetooth'] = bluetooth_report

        # 3. AppleAuthStore (libunixnu_apple_auth_store.dylib + unixnu-anisetted + unixnu-nacd + optional unixnu-sapd).
        owner_daemon_dirs = []
        if request.get('apple_auth_compat', True) and addon is not None:
            auth_res = build_apple_auth_store(device, work, pagesize)
            candidate = work / 'apple-auth-addon.bin'
            script('addon-add-dir.py', addon, candidate,
                   'lib', auth_res['lib_dir'],
                   'bin', auth_res['bin_dir'])
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            owner_daemon_dirs.append(auth_res['daemons_dir'])
            summary['apple_auth_store'] = {
                'binaries': auth_res['binaries'],
                'compat': auth_res['compat'],
            }

        # 4. QcomCellularAgent (fuxi-cellular LaunchDaemon + Mav25 preboot manifest/apticket fallback).
        if request.get('cellular', True) and addon is not None:
            cell_res = build_cellular_agent(device, work, pagesize, request=request)
            candidate = work / 'cellular-addon.bin'
            script('addon-add-dir.py', addon, candidate,
                   'bin', cell_res['bin_dir'],
                   'bbfw', cell_res['bbfw_dir'])
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            owner_daemon_dirs.append(cell_res['daemons_dir'])
            summary['cellular'] = {
                'cdhash': cell_res['cdhash'],
                'sha256': cell_res['sha256'],
                'bbfw_staged': cell_res.get('bbfw_staged'),
                'manifest_source': cell_res['manifest_source'],
            }

        # 4b. Debug SSH server (Dropbear) + fuxi-sh diagnostic/live-log shell.
        if request.get('debug_ssh', True) and addon is not None:
            ssh_res = build_debug_ssh(device, work, pagesize)
            candidate = work / 'debug-ssh-addon.bin'
            ssh_dirs = ['bin', ssh_res['bin_dir']]
            if ssh_res['etc_dir'] is not None:
                ssh_dirs += ['etc/dropbear', ssh_res['etc_dir']]
            script('addon-add-dir.py', addon, candidate, *ssh_dirs)
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            owner_daemon_dirs.append(ssh_res['daemons_dir'])
            summary['debug_ssh'] = ssh_res['report']

        # 5. Wi-Fi userspace + merged 16 KiB-signed OS xpc/launchd.plist containing ALL owner daemons.
        if request.get('wifi_tool') and addon is not None:
            wifi = work / 'wifi'
            run(sys.executable, resolve_device_tool(device, request['wifi_tool']),
                wifi, request['wifi_target'],
                '--unixnu', ROOT,
                '--component', device / 'drivers/Ath12kWifi',
                '--pagesize', str(pagesize))
            wifi_report = json.loads((wifi / 'report.json').read_text())
            owner_daemon_dirs.insert(0, wifi / 'daemons')
            extra = []
            if wifi_report.get('firmware_prefix'):
                extra += [wifi_report['firmware_prefix'], wifi / 'firmware']

            merged_daemons = work / 'merged-daemons'
            merged_daemons.mkdir(exist_ok=True)
            for ddir in owner_daemon_dirs:
                if ddir.is_dir():
                    for plist_file in sorted(ddir.glob('*.plist')):
                        shutil.copy2(plist_file, merged_daemons / plist_file.name)

            mount = shared_mount
            if True:
                cache_report = merge_launchd_cache(
                    mount / 'System/Library/xpc/launchd.plist',
                    merged_daemons,
                    wifi / 'xpc/launchd.plist',
                    request.get('launchd_job_environment'),
                    bluetooth_report.get('launchd_job_overrides') if bluetooth_report else None,
                )
            cache_report.update(sign_launchd_cache(wifi / 'xpc/launchd.plist', pagesize=pagesize))
            extra += ['xpc', wifi / 'xpc']
            (out / 'wifi-launchd-cache.json').write_text(json.dumps(cache_report, indent=2) + '\n')

            candidate = work / 'wifi-addon.bin'
            script('addon-add-dir.py', addon, candidate,
                   request.get('wifi_bin_prefix', 'wifi-bin'), wifi / 'bin',
                   'etc/wifi', wifi / 'etc/wifi',
                   wifi_report.get('daemons_prefix', 'daemons'), merged_daemons,
                   *extra)
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            (out / 'wifi-service.json').write_bytes((wifi / 'report.json').read_bytes())
            summary['wifi'] = wifi_report
            summary['launchd_cache'] = cache_report

        # 6. Firmware tools (vpu30_4v.mbn, CAMERA_ICP.mbn) + QcomQshSensors pack (sensors/pack.bin).
        for tool in request.get('firmware_tools', []):
            stem = Path(tool).stem
            stage = work / ('firmware-' + stem)
            run(sys.executable, resolve_device_tool(device, tool), stage)
            staged = json.loads((stage / 'report.json').read_text())
            prefix, directory = staged['firmware_prefix'], staged['directory']
            candidate = work / ('firmware-' + stem + '-addon.bin')
            script('addon-add-dir.py', addon, candidate, prefix, stage / directory)
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            (out / ('firmware-' + stem + '.json')).write_bytes((stage / 'report.json').read_bytes())

        sensors_pack = next(
            (p for p in (device / '.cache/firmware/fuxi/sensors-pack.bin',
                         ROOT / '.cache/firmware/fuxi/sensors-pack.bin') if p.is_file()),
            None,
        )
        if sensors_pack is not None and addon is not None:
            sensors_dir = work / 'sensors-stage'
            sensors_dir.mkdir(parents=True, exist_ok=True)
            shutil.copy2(sensors_pack, sensors_dir / 'pack.bin')
            candidate = work / 'sensors-addon.bin'
            script('addon-add-dir.py', addon, candidate, 'sensors', sensors_dir)
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            summary['sensors_pack_sha256'] = hashlib.sha256(sensors_pack.read_bytes()).hexdigest()

        # 7. V57AP AppSync (16 KiB signed).
        appsync_report = None
        if request.get('appsync') and addon is not None:
            appsync = work / 'appsync'
            mount = shared_mount
            if True:
                run(sys.executable, device / 'scripts/build-appsync.py',
                    '--unixnu', ROOT,
                    '--os-root', mount,
                    '--output', appsync,
                    '--pagesize', str(pagesize))
            appsync_report = json.loads((appsync / 'report.json').read_text())
            directories = [arg for prefix, directory in appsync_report['directories'].items()
                           for arg in (prefix, appsync / directory)]
            candidate = work / 'appsync-addon.bin'
            script('addon-add-dir.py', addon, candidate, *directories)
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            (out / 'appsync-service.json').write_bytes((appsync / 'report.json').read_bytes())
            summary['appsync'] = appsync_report

        # 7b. V57AP CMCapture hardware-capability overlay (derived at build time from read-only IPSW OS mount).
        if addon is not None:
            cmcam = work / 'cmcapture-v57'
            mount = shared_mount
            if True:
                run(sys.executable, device / 'scripts/stage-cmcapture-v57.py',
                    '--os-root', mount,
                    '--output', cmcam,
                    '--tele-output', work / 'cmcapture-tele',
                    '--tele-cache', device / '.cache/cmcapture-tele')
            cmcam_report = json.loads((cmcam / 'report.json').read_text())
            candidate = work / 'cmcapture-v57-addon.bin'
            script('addon-add-dir.py', addon, candidate, 'cmcapture-v57', cmcam / 'V57',
                   'cmcapture-tele', work / 'cmcapture-tele/V57')
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            (out / 'cmcapture-v57.json').write_bytes((cmcam / 'report.json').read_bytes())
            summary['cmcapture_v57'] = cmcam_report

            # The same capabilities for the camera interface (libunixnu_camera_caps.dylib).
            caps = build_camera_caps(device, work, pagesize)
            candidate = work / 'camera-caps-addon.bin'
            script('addon-add-dir.py', addon, candidate, 'lib', caps['lib_dir'])
            addon = out / 'gpuaddon.bin'
            candidate.replace(addon)
            summary['camera_caps'] = {'cdhash': caps['cdhash']}

        # 8. Owner trust cache (Apple IPSW trust caches + all NGPUADD2 executable & launchd-cache CDHashes).
        hashes = addon_hashes(
            addon, work / 'addon-verify',
            appsync_report['system_executables'] if appsync_report else None,
        ) if addon else []
        if trust is None:
            original = work / 'apple-trust.bundle'
            script('bundle-ipsw-trust.py', original, *request['trust_modules'])
            candidate = work / 'owner-trust.bundle'
            if hashes:
                script('trust-append-module.py', original, candidate, *hashes)
            else:
                original.replace(candidate)
            trust = out / 'owner-trust.bundle'
            candidate.replace(trust)
        elif hashes:
            data = trust.read_bytes()
            count = struct.unpack_from('<I', data)[0]
            offsets = list(struct.unpack_from(f'<{count}I', data, 4)) + [len(data)]
            known = set()
            for index in range(count):
                module = data[offsets[index]:offsets[index + 1]]
                version, _, entries = struct.unpack_from('<I16sI', module)
                stride = {0: 20, 1: 22, 2: 24}.get(version)
                if stride is None or len(module) != 24 + entries * stride:
                    raise SystemExit('invalid original trust module')
                known.update(module[24 + i * stride:44 + i * stride].hex() for i in range(entries))
            missing = sorted(set(hashes) - known)
            if missing:
                candidate = work / 'owner-trust.bundle'
                script('trust-append-module.py', trust, candidate, *missing)
                trust = out / 'owner-trust.bundle'
                candidate.replace(trust)

        summary['addon_bytes'] = addon.stat().st_size if addon else 0
        summary['addon_sha256'] = hashlib.sha256(addon.read_bytes()).hexdigest() if addon else ''
        summary['owner_cdhashes'] = hashes
        (out / 'gpuaddon.json').write_text(json.dumps(summary, indent=2) + '\n')
        (out / 'generated.json').write_text(json.dumps(dict(
            data_ramdisk=str(seed),
            gpu_addon=str(addon) if addon else None,
            trust_cache=str(trust),
        ), indent=2) + '\n')
        if use_cache and fingerprint and addon and trust and addon.is_file() and trust.is_file():
            cache_file.write_text(json.dumps(dict(
                fingerprint=fingerprint,
                addon_bytes=summary['addon_bytes'],
                addon_sha256=summary['addon_sha256'],
                trust_sha256=_sha256_file(trust),
                owner_cdhashes_count=len(hashes),
            ), indent=2) + '\n')
        print(f'PASS: fuxi runtime ready ({summary["addon_bytes"]} B addon, {len(hashes)} owner CDHashes, pagesize={pagesize})')


if __name__ == '__main__':
    main()
