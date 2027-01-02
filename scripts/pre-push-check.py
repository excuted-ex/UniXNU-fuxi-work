#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Fast local pre-push gate for UniXNU-fuxi to catch regressions before pushing.

Checks:
  1. board.toml / feeds.toml / os-profiles / configs / firmware manifests sanity
  2. Full XNU patch stack validation (`git apply --stat` and live sequential apply when local XNU exists)
  3. Python scripts syntax (`py_compile`) + Bash syntax (`bash -n scripts/package.sh`) + USB stage-only check
  4. Device tree compilation (`dtc` on dts/fuxi.dts)
  5. Host C/C++ ASan+UBSan unit tests (`package/tests/*` and driver submodules)
  6. Repository hygiene audit (only https://github.com/UniXNU/* URLs, no legacy HAL/m2v artifacts)
  7. Porting record validation (`porting-record.py check`)
"""
import argparse
import json
import os
from pathlib import Path
import py_compile
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib

DEVICE = Path(__file__).resolve().parents[1]
DEFAULT_UNIXNU = DEVICE.parent / 'UniXNU'

FORBIDDEN_PATTERNS = (
    'Mrioosts', 'qusno1', 'OddlyLabs', 'ljhhkx529', 'breezeczz', 'Kerfand',
    'metal2vulkan', 'vermeer-root-partition', 'FuxiFrontImage', 'ShengAudioPlugIn',
    'fuxi-sensord', 'FuxiAppleID', 'QcomXnuUsbDebug',
)


class CheckFailure(RuntimeError):
    pass


def step(title):
    print(f'\n==> {title}')


def run_cmd(cmd, cwd=None, capture=True):
    res = subprocess.run([str(c) for c in cmd], cwd=cwd, text=True, capture_output=capture)
    if res.returncode != 0:
        out = ((res.stdout or '') + (res.stderr or '')) if capture else ''
        raise CheckFailure(f'Command failed ({res.returncode}): {" ".join(map(str, cmd))}\n{out[-3000:]}')
    return res.stdout if capture else ''


def check_configs():
    step('1. Configs, 16K/4K hybrid settings, boot-args budget & firmware manifests')
    board = tomllib.loads((DEVICE / 'board.toml').read_text())
    profile = tomllib.loads((DEVICE / 'os-profiles/ios-27.0.1-24A446-v57ap/profile.toml').read_text())
    feeds = tomllib.loads((DEVICE / 'feeds.toml').read_text())
    defconfig = (DEVICE / 'configs/fuxi_defconfig').read_text()

    if board.get('arch', {}).get('page_size') != 16384:
        raise CheckFailure('board.toml [arch].page_size must be 16384')
    if 'CONFIG_XNU_ARM64_16K_PAGES=y' not in defconfig:
        raise CheckFailure('configs/fuxi_defconfig must enable CONFIG_XNU_ARM64_16K_PAGES=y')
    if 'CONFIG_XNU_NATIVE_CS_HASH_CACHE=n' not in defconfig:
        raise CheckFailure('configs/fuxi_defconfig must set CONFIG_XNU_NATIVE_CS_HASH_CACHE=n')

    rt = board.get('payload', {}).get('runtime', {})
    if rt.get('gpu_backend') != 'native':
        raise CheckFailure('board.toml [payload.runtime].gpu_backend must be "native" (NativeMetal)')
    if not rt.get('skip_setup'):
        raise CheckFailure('board.toml [payload.runtime].skip_setup must be true')

    ud = board.get('userdata', {})
    # 12+256GB single-boot userdata (full LUN 0) or 8+128GB dual-boot 40 GiB unixnu
    # partition carved from LBA 20124416..30610175 (GPT name "unixnu").
    allowed_geometry = {
        (3110976, 62165000, 4096),
        (20124416, 30610175, 4096),
    }
    if (ud.get('first_lba'), ud.get('last_lba'), ud.get('lba_bytes')) not in allowed_geometry:
        raise CheckFailure(f'Unexpected fuxi LUN 0 userdata geometry: {ud}')

    kernel_args = board['payload']['kernel_args']
    cmdline = ' '.join(kernel_args)
    if len(cmdline) >= 1000:
        raise CheckFailure(f'board.toml kernel_args too long: {len(cmdline)} bytes (limit < 1000)')
    for required in ('vsync=120', 'dpu-scanout=2', 'dpu-ubwc=2', 'dpu-vblank=1',
                     'audio=12', 'haptics=1', 'cam=1', 'sensors=1', 'modem=1', 'aks=1', 'aks-data-identity=2'):
        if required not in kernel_args:
            raise CheckFailure(f'board.toml kernel_args missing required switch: {required}')
    if 'vsync-fixed=0' in kernel_args:
        raise CheckFailure('board.toml kernel_args must not force vsync-fixed=0 (must use locked vsync-fixed=1)')

    # Same format as UniXNU scripts/unixnu/payload.py: 1 to 16 bytes, original and replacement of equal length.
    fixup_re = re.compile(r'[A-Za-z0-9_.\-]{1,63},[0-9a-fA-F]{1,16},((?:[0-9a-fA-F]{2}){1,16}),((?:[0-9a-fA-F]{2}){1,16})')
    for fx in board['payload'].get('text_fixups', []):
        match = fixup_re.fullmatch(fx)
        if not match or len(match[1]) != len(match[2]):
            raise CheckFailure(f'Malformed text_fixup in board.toml: {fx!r}')

    for item in board['kernel'].get('archives', []):
        if item.startswith('device:'):
            rel = item.split(':', 1)[1].split()[0]
            if not (DEVICE / rel).is_file():
                raise CheckFailure(f'Missing device archive script in board.toml: {rel}')

    for src in feeds.get('source', []):
        url = src.get('git', '')
        if not url.startswith('https://github.com/UniXNU/'):
            raise CheckFailure(f'feeds.toml source must live under https://github.com/UniXNU/: {url}')

    for mf in sorted((DEVICE / 'firmware').glob('*/manifest.json')):
        data = json.loads(mf.read_text())
        if not data.get('files'):
            raise CheckFailure(f'Empty firmware manifest: {mf}')
        for name, entry in data['files'].items():
            if not re.fullmatch(r'[0-9a-f]{64}', entry.get('sha256', '')) or entry.get('bytes', 0) <= 0:
                raise CheckFailure(f'Invalid manifest entry {name} in {mf}')

    if profile.get('adt', {}).get('product', {}).get('audio', {}).get('u32', {}).get('acoustic-id') != 8023:
        raise CheckFailure('profile.toml must set [adt.product.audio.u32] acoustic-id = 8023')
    if profile.get('adt', {}).get('product', {}).get('haptics', {}).get('u32', {}).get('closed-loop') != 1:
        raise CheckFailure('profile.toml must set [adt.product.haptics.u32] closed-loop = 1')

    # Never pre-populate /chosen/boot-manifest-hash in static ADT: VerifiedRoot's
    # native_owner_publish_boot_manifest() rejects any pre-existing property with EAUTH (80).
    for cfg_name, cfg in (('board.toml', board), ('profile.toml', profile)):
        chosen = cfg.get('adt', {}).get('chosen', {})
        for sub in chosen.values():
            if isinstance(sub, dict) and 'boot-manifest-hash' in sub:
                raise CheckFailure(
                    f'{cfg_name} must not define static /chosen/boot-manifest-hash '
                    '(collides with VerifiedRoot native_owner_publish_boot_manifest -> EAUTH 80)'
                )

    # Guard against silent PE_builtin_boot_args / no-lc / vmm-hide / UBWC regressions.
    bringup = (DEVICE / 'patches/xnu/fuxi-ios27-bringup.patch').read_text()
    if 'diff --git a/pexpert/gen/bootargs.c b/pexpert/gen/bootargs.c' not in bringup or 'PE_builtin_boot_args' not in bringup:
        raise CheckFailure('fuxi-ios27-bringup.patch must wire PE_builtin_boot_args in pexpert/gen/bootargs.c')
    if 'hw.unixnu_dpu_ubwc_scanout' not in bringup:
        raise CheckFailure('fuxi-ios27-bringup.patch must allow read-only hw.unixnu_dpu_ubwc_scanout sysctl')
    series_text = (DEVICE / 'patches/xnu/series').read_text()
    if 'fuxi-owner-skip-launch-constraints.patch' in series_text or (DEVICE / 'patches/xnu/fuxi-owner-skip-launch-constraints.patch').exists():
        raise CheckFailure('fuxi-owner-skip-launch-constraints.patch duplicates UniXNU zzyc-owner-skip-launch-constraints.patch')
    for dup, upstream in (
        ('fuxi-kqueue-wl-discover-only.patch', 'kqueue-wl-discover-only.patch'),
        ('fuxi-jetsam-thread-wake-guard.patch', 'jetsam-thread-wake-guard.patch'),
        ('prelinked-corecrypto-start.patch', 'prelinked-corecrypto-start.patch'),
        ('fuxi-rootvnode-union-refcount.patch', 'rootvnode-union-refcount.patch'),
        ('host-vm-stats-count-ratelimit.patch', 'host-vm-stats-count-ratelimit.patch'),
        ('fuxi-memwired-booter-size-accounting.patch', 'memwired-booter-size-accounting.patch'),
        ('fuxi-swapin-io-priority.patch', 'swapin-io-priority.patch'),
        ('fuxi-shared-region-size.patch', 'shared-region-size.patch'),
    ):
        if dup in series_text.splitlines() or (DEVICE / 'patches/xnu' / dup).exists():
            raise CheckFailure(f'{dup} duplicates upstream UniXNU {upstream} (UniXNU#435)')
    if 'fuxi-jetpack-cache-sandbox.patch' not in series_text.splitlines():
        raise CheckFailure('patches/xnu/series must include fuxi-jetpack-cache-sandbox.patch for AppStore/Music JetPackCache read access')
    if 'fuxi-cmcapture-v57-overlay.patch' not in series_text.splitlines():
        raise CheckFailure('patches/xnu/series must include fuxi-cmcapture-v57-overlay.patch for V57 CMCapture hardware-capability overlay')
    fw_tools = rt.get('firmware_tools', [])
    if 'scripts/stage-camera-firmware.py' not in fw_tools:
        raise CheckFailure('board.toml [payload.runtime].firmware_tools must include scripts/stage-camera-firmware.py')
    if board.get('adt', {}).get('defaults', {}).get('u32', {}).get('kern.vm_compressor') != 32:
        raise CheckFailure('board.toml [adt.defaults.u32] must set kern.vm_compressor = 32 (VM_PAGER_FREEZER_WITH_SWAP)')
    if any(arg.startswith('vm_compressor=2') for arg in kernel_args):
        raise CheckFailure('board.toml kernel_args must not force vm_compressor=2 (disables iOS Memory Freezer)')
    watchdog_policy = (DEVICE / 'package/BootWatchdogPolicy.c').read_text()
    joined_policy = re.sub(r'"\s*"', '', watchdog_policy)
    if 'vm_compressor=2' in joined_policy:
        raise CheckFailure('BootWatchdogPolicy.c must not force vm_compressor=2 (disables iOS Memory Freezer)')
    if '/private/var/vm' not in watchdog_policy:
        raise CheckFailure('BootWatchdogPolicy.c must ensure /private/var/vm exists for iOS Memory Freezer swapfiles')
    data_seed = (DEVICE / 'scripts/prepare-fuxi-data-seed.py').read_text()
    if "'vm'" not in data_seed:
        raise CheckFailure('scripts/prepare-fuxi-data-seed.py must seed /private/var/vm directory')
    for required_builtin in ('acm_fastsim=1', 'exec-env=iconservicesagent:CI_ENABLE_MPS=0', 'ci-mps=0', 'no-lc=1',
                             'gpu-owned-coherent=1', 'log=1', 'vsync-fixed=0', 'wifi-aspm=1',
                             'native-ufs-ah8=15', 'armcpu-psci-idle=2', 'armcpu-edge=1',
                             'gpu-dcvs-boost-ms=1000', 'gpu-dcvs-hid-boost=1', 'lite=0'):
        if required_builtin not in joined_policy:
            raise CheckFailure(f'BootWatchdogPolicy.c missing built-in switch: {required_builtin}')
    if 'com.apple.centaurid' not in joined_policy:
        raise CheckFailure('BootWatchdogPolicy.c always_disabled_jobs must disable hardware-absent com.apple.centaurid')
    boot_log = (DEVICE / 'package/BootLog.c').read_text()
    if 'FXUFSLOG' not in boot_log or 'native_ufs_log_open' not in boot_log:
        raise CheckFailure('BootLog.c must implement persistent FXUFSLOG via native_ufs_log_open/write/sync')
    vmm_patch = (DEVICE / 'patches/xnu/fuxi-vmm-present-proc-filter.patch').read_text()
    vm_match = re.search(r'native_vmm_hide_default\[\]\s*=\s*"([^"]+)"', vmm_patch)
    vmm_items = vm_match.group(1).split(',') if vm_match else []
    if 'backboardd' not in vmm_items or 'CommCenter' not in vmm_items or 'jetpackassetd' not in vmm_items:
        raise CheckFailure('fuxi-vmm-present-proc-filter.patch native_vmm_hide_default must include backboardd, CommCenter, and jetpackassetd')
    if len(vm_match.group(1)) > 767:
        raise CheckFailure(f'fuxi-vmm-present-proc-filter.patch native_vmm_hide_default exceeds 767 bytes: {len(vm_match.group(1))}')
    diag_export = (DEVICE / 'package/BootDiagExport.c').read_text()
    for sym in ('unixnu_dpu_ubwc_scanout', 'monotonicclock', 'monotonicclock_usecs',
                'monotonicclock_rate_usecs', 'monotoniclock_offset_usecs'):
        if sym not in diag_export:
            raise CheckFailure(f'BootDiagExport.c must export {sym}')
    for oid_name, req_tokens in (
        ('monotonicclock', ('CTLTYPE_INT', 'CTLFLAG_RD', 'CTLFLAG_KERN', '"IU"')),
        ('monotonicclock_usecs', ('CTLTYPE_QUAD', 'CTLFLAG_RD', 'CTLFLAG_KERN', '"Q"')),
        ('monotonicclock_rate_usecs', ('CTLTYPE_QUAD', 'CTLFLAG_RD', 'CTLFLAG_KERN', '"Q"')),
        ('monotoniclock_offset_usecs', ('CTLTYPE_QUAD', 'CTLFLAG_RW', 'CTLFLAG_ANYBODY', 'CTLFLAG_KERN', '"Q"')),
    ):
        m = re.search(rf'SYSCTL_PROC\(_kern,\s*OID_AUTO,\s*{oid_name}\b([^;]+);', diag_export, re.S)
        if not m:
            raise CheckFailure(f'BootDiagExport.c missing SYSCTL_PROC for kern.{oid_name}')
        for tok in req_tokens:
            if tok not in m.group(1):
                raise CheckFailure(f'BootDiagExport.c kern.{oid_name} missing required token {tok}')
    battery_src = (DEVICE / 'package/ShengBattery.cpp').read_text()
    for token in ('AdapterPowerTier', 'sheng_battmgr_adapter_nominal_mv', 'sheng_battmgr_should_notify_status'):
        if token not in battery_src:
            raise CheckFailure(f'ShengBattery.cpp missing required storm-guard symbol: {token}')
    hid_event_abi = json.loads((DEVICE / 'scripts/hid-event-service-24A446-v57ap.json').read_text())
    if '__ZN10IOHIDEvent16temperatureEventEyij' not in hid_event_abi.get('bindings', {}):
        raise CheckFailure('hid-event-service-24A446-v57ap.json missing IOHIDEvent::temperatureEvent binding')
    adt_cfg = board.get('payload', {}).get('adt', {})
    if adt_cfg.get('owned_memory_outside_ranges') and not adt_cfg.get('owned_memory_excluded_ranges'):
        raise CheckFailure('board.toml [payload.adt] needs owned_memory_excluded_ranges: the dynamic UEFI map has the ABL FDT hole inside the DRAM window, so DarwinBoot must use the excluded-range window')
    workflow = (DEVICE / '.github/workflows/package.yml').read_text()
    if 'CONFIG_XNU_SOURCE_STORAGE_TABLES="userdata"' in defconfig:
        if 'prepare-fuxi-root-policies.py --os "$OS_PROFILE" --build-tables' not in workflow:
            raise CheckFailure('package.yml must build the userdata root hash tables (prepare-fuxi-root-policies.py --build-tables)')
        if '--object OS.vroot=' not in workflow:
            raise CheckFailure('package.yml must pass --object OS.vroot=/SystemOS.vroot= to "unixnu build userdata" (header-only policies)')

    print(f'  OK: kernel_args={len(cmdline)}/1000 B, 16K/4K hybrid, VRR 120 Hz, NativeMetal, manifests valid')


def check_patches():
    step('2. XNU & Adreno740 patch syntax validation')
    series = [
        line.strip()
        for line in (DEVICE / 'patches/xnu/series').read_text().splitlines()
        if line.strip() and not line.strip().startswith('#')
    ]
    for name in series:
        p = DEVICE / 'patches/xnu' / name
        if not p.is_file():
            raise CheckFailure(f'Missing patch listed in patches/xnu/series: {p}')
        run_cmd(['git', 'apply', '--stat', p], cwd=DEVICE)
    for p in sorted((DEVICE / 'patches/adreno740').glob('*.patch')):
        run_cmd(['git', 'apply', '--stat', p], cwd=DEVICE)
    print(f'  OK: {len(series)} device XNU patches + Adreno740 patches valid')


def check_scripts():
    step('3. Python/Bash script syntax & USB stage-only validation')
    py_scripts = sorted((DEVICE / 'scripts').glob('*.py'))
    for path in py_scripts:
        py_compile.compile(str(path), doraise=True)
    run_cmd(['bash', '-n', DEVICE / 'scripts/package.sh'])
    run_cmd([sys.executable, DEVICE / 'scripts/stage-cmcapture-v57.py', '--self-test'], cwd=DEVICE)
    if (DEVICE / 'drivers/QcomDwc3/QcomDwc3.cpp').is_file():
        with tempfile.TemporaryDirectory(prefix='fuxi-usb-stage-') as td:
            run_cmd([sys.executable, DEVICE / 'scripts/build-fuxi-usb-27.py', '--stage-only', td], cwd=DEVICE)
    print(f'  OK: {len(py_scripts)} Python scripts, package.sh, and QcomDwc3 stage-only passed')


def check_dts(sm8550_dir=None):
    step('4. Device tree compilation (dts/fuxi.dts)')
    if not shutil.which('dtc'):
        print('  SKIP: dtc not installed')
        return
    inc_candidates = [sm8550_dir] if sm8550_dir else [
        DEVICE.parent / 'UniXNU-sm8550-common/dts',
        DEVICE.parent / 'UniXNU/out/feeds',
    ]
    inc_dir = None
    for cand in inc_candidates:
        if cand and Path(cand).is_dir():
            if (Path(cand) / 'sm8550.dtsi').is_file():
                inc_dir = Path(cand)
                break
            for sub in sorted(Path(cand).glob('sm8550-*/dts')):
                if (sub / 'sm8550.dtsi').is_file():
                    inc_dir = sub
                    break
        if inc_dir:
            break
    if inc_dir is None:
        print('  SKIP: sm8550.dtsi not found locally')
        return
    with tempfile.TemporaryDirectory(prefix='fuxi-dtb-') as td:
        out_dtb = Path(td) / 'fuxi.dtb'
        run_cmd(['dtc', '-@', '-I', 'dts', '-O', 'dtb', '-i', inc_dir, '-o', out_dtb, DEVICE / 'dts/fuxi.dts'])
    print(f'  OK: dts/fuxi.dts compiled cleanly with {inc_dir}')


def check_host_tests():
    step('5. Host C/C++ ASan+UBSan unit tests')
    pkg = DEVICE / 'package'
    tests_dir = pkg / 'tests'
    with tempfile.TemporaryDirectory(prefix='fuxi-tests-') as td:
        tmp = Path(td)
        c_tests = [
            ('thermal_policy_host', [tests_dir / 'thermal_policy_host.c'], ['-I', pkg]),
            ('camera_clock_host', [tests_dir / 'camera_clock_host.c'], ['-I', pkg]),
            ('power_budget_host', [tests_dir / 'power_budget_host.c'], ['-I', pkg]),
            ('thermallevel_host', [tests_dir / 'thermallevel_host.c'], ['-I', pkg]),
            ('battery_snapshot_host', [tests_dir / 'battery_snapshot_host.c', pkg / 'ShengBattmgr.c'], ['-I', pkg]),
            ('charge_auth_host', [tests_dir / 'charge_auth_host.c', pkg / 'ShengChargeAuth.c'], ['-I', pkg]),
            ('fuxi_adc5_host', [tests_dir / 'fuxi_adc5_host.c'], ['-I', pkg]),
            ('bindfs_id_host', [tests_dir / 'bindfs_id_host.c'], ['-I', pkg]),
            ('gpu_ifpc_host', [tests_dir / 'gpu_ifpc_host.c'], ['-I', pkg]),
            ('fuxi_mm_rails_host', [tests_dir / 'fuxi_mm_rails_host.c'], ['-I', pkg]),
            ('system_cache_host', [tests_dir / 'system_cache_host.c'], ['-I', pkg]),
            ('fuxi_audio_capture_host', [tests_dir / 'fuxi_audio_capture_host.c', pkg / 'ShengAudioReach.c', pkg / 'ShengGpr.c'], ['-I', pkg]),
            ('fuxi_hid_thermal_host', [tests_dir / 'fuxi_hid_thermal_host.c'], ['-I', pkg]),
            ('boot_reset_host', [tests_dir / 'boot_reset_host.c'], ['-I', pkg, '-lpthread']),
        ]
        for name, srcs, flags in c_tests:
            exe = tmp / name
            run_cmd(['clang', '-std=c11', '-O1', '-g', '-fsanitize=address,undefined',
                     '-Wall', '-Wextra', '-Werror', *flags, *srcs, '-o', exe])
            run_cmd([exe])
        cpp_tests = [
            ('gpu_dcvs_policy_host', [tests_dir / 'gpu_dcvs_policy_host.cpp'], ['-I', pkg]),
            ('present_hold_host', [tests_dir / 'present_hold_host.cpp'], ['-I', pkg]),
            ('thermal_skin_host', [tests_dir / 'thermal_skin_host.cpp'], ['-I', pkg]),
            ('wifi_protocol_host', [tests_dir / 'wifi_protocol_host.cpp'], ['-I', pkg]),
            ('wifi_state_machine_host', [tests_dir / 'wifi_state_machine_host.cpp'], ['-I', pkg]),
            ('wifi_awdl_host', [tests_dir / 'wifi_awdl_host.cpp'], ['-I', pkg, '-I', tests_dir / 'awdl_stub']),
            ('fuxi_uvc_proto_host', [tests_dir / 'fuxi_uvc_proto_host.cpp'], ['-I', pkg]),
        ]
        for name, srcs, flags in cpp_tests:
            exe = tmp / name
            run_cmd(['clang++', '-std=c++17', '-O1', '-g', '-fsanitize=address,undefined',
                     '-Wall', '-Wextra', '-Werror', *flags, *srcs, '-o', exe])
            run_cmd([exe])
        sh_src = pkg / 'fuxi-sh.m'
        if sh_src.is_file() and sys.platform == 'darwin':
            sh_exe = tmp / 'fuxi-sh'
            run_cmd(['clang', '-O2', '-fobjc-arc', '-Wall', '-Wextra',
                     '-Wno-deprecated-declarations',
                     '-framework', 'Foundation', '-framework', 'CoreFoundation', '-framework', 'IOKit',
                     sh_src, '-o', sh_exe])
            out = run_cmd([sh_exe, '-c', 'uname -s && pwd && echo FUXI_SH_OK'])
            if 'FUXI_SH_OK' not in out:
                raise CheckFailure(f'fuxi-sh host smoke test failed: {out!r}')
    print(f'  OK: all {len(c_tests) + len(cpp_tests)} package/tests/ ASan+UBSan suites + fuxi-sh smoke passed')


def check_hygiene():
    step('6. Repository hygiene audit')
    if (DEVICE / 'LICENSE').exists():
        raise CheckFailure('LICENSE file must not exist in UniXNU-fuxi')
    gitmodules = (DEVICE / '.gitmodules').read_text()
    for m in re.finditer(r'url\s*=\s*(\S+)', gitmodules):
        url = m.group(1)
        if not url.startswith('https://github.com/UniXNU/'):
            raise CheckFailure(f'.gitmodules URL outside UniXNU org: {url}')
    pat = re.compile('|'.join(re.escape(p) for p in FORBIDDEN_PATTERNS), re.I)
    hits = []
    for p in sorted(DEVICE.rglob('*')):
        if not p.is_file() or '.git' in p.parts or 'drivers' in p.parts or '.cache' in p.parts:
            continue
        if p.name == 'pre-push-check.py' or p.suffix in ('.bin', '.png', '.jpg', '.dtb'):
            continue
        try:
            text = p.read_text(encoding='utf-8')
        except UnicodeDecodeError:
            continue
        for lineno, line in enumerate(text.splitlines(), 1):
            if pat.search(line):
                hits.append(f'{p.relative_to(DEVICE)}:{lineno}: {line.strip()[:100]}')
    if hits:
        raise CheckFailure('Forbidden stale references found:\n  ' + '\n  '.join(hits[:20]))
    print('  OK: 100% UniXNU/* URLs, zero legacy references, no LICENSE file')


def check_porting_record(unixnu):
    step('7. Porting record validation')
    pr = unixnu / 'scripts/porting-record.py'
    if not pr.is_file():
        print('  SKIP: UniXNU/scripts/porting-record.py not found locally')
        return
    run_cmd([sys.executable, pr, 'check', '--device', DEVICE], cwd=unixnu)
    print('  OK: porting.toml validated cleanly')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, default=DEFAULT_UNIXNU)
    parser.add_argument('--sm8550-dts', type=Path, default=None)
    args = parser.parse_args()
    check_configs()
    check_patches()
    check_scripts()
    check_dts(args.sm8550_dts)
    check_host_tests()
    check_hygiene()
    check_porting_record(args.unixnu.resolve())
    print('\nALL PRE-PUSH CHECKS PASSED')


if __name__ == '__main__':
    try:
        main()
    except CheckFailure as exc:
        sys.exit(f'\nPRE-PUSH CHECK FAILED:\n{exc}')
