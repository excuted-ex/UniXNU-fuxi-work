#!/usr/bin/env python3
"""Add the GMU kit, firmware planner, Adreno 740 driver objects, and fuxi-signed ZAP firmware to libAdreno740.a."""
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path.cwd().resolve()
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
sys.path.insert(0, str(ROOT / 'scripts'))
from kernel_target import TRIPLE

# Xiaomi 13 (fuxi) production Xiaomi SecureBoot-signed ZAP ELF (12,088 B):
#   - OS3.0.310.0.WMCCNXM odm/firmware/a740_zap.mbn (zero-config extracted by extract-fuxi-firmware.py)
#   - Legacy Xiaomi HyperOS a740_zap.mbn (when supplied out-of-band via FUXI_A740_ZAP_MBN)
FUXI_ZAP_BYTES = 12088
FUXI_ZAP_SHA256S = {
    'c6e6297e05dd3e97d65fa230d9a19064a6a387fec9628246ef819ff480efa282',  # OS3.0.310.0.WMCCNXM
    '4d6dc27cd353e5833e18c7566e0d7f8d91e2357eb99dac1ff4915d7a581ed587',  # legacy HyperOS
}

c_recipe = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json').read_text().strip().rstrip(','))
cxx_recipe = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
out = ROOT / 'build/adreno740'
out.mkdir(parents=True, exist_ok=True)

sources = [ROOT / 'kits/Sm8550Platform' / name for name in ('ShengGmu.c', 'ShengGmuCommandDb.c')]
sources += [ROOT / 'kits/fuxi/ShengGmuVotes.c']
sources += [ROOT / 'kits/AdrenoFirmware' / name for name in
            ('AdrenoHfi.c', 'AdrenoHfiStartup.c', 'AdrenoHfiVotes.c', 'AdrenoFirmware.c')]
sources += sorted(p for p in (ROOT / 'kits/ArmSmmu4K').glob('ArmSmmu4K*.c'))
sources += [ROOT / 'kits/AdrenoPM4/AdrenoPM4.c']

objects = []
driver = ROOT / 'drivers/Adreno740'
staged = out / 'fuxi-src'
if staged.exists():
    shutil.rmtree(staged)
shutil.copytree(driver, staged, ignore=shutil.ignore_patterns('.git'))
for name in ('cpu-table-replay.patch',):
    subprocess.run(['patch', '-f', '-F', '0', '-p1', '-i', DEVICE / 'patches/adreno740' / name],
                   cwd=staged, check=True)
trace_hash = hashlib.sha256()
for path in sorted(driver.glob('Native*')):
    if path.is_file():
        trace_hash.update(path.name.encode())
        trace_hash.update((staged / path.name).read_bytes())
trace_id = trace_hash.hexdigest()[:16]
(out / 'gpu-trace-build.json').write_text(json.dumps({
    'source_sha256': trace_hash.hexdigest(),
    'trace_source_id': trace_id,
    'target': TRIPLE,
}, indent=2) + '\n')

sources += [staged / path.name for path in sorted(driver.glob('NativeAdreno*.cpp'))
            if path.name not in ('NativeAdrenoClient.cpp', 'NativeAdrenoService.cpp', 'NativeAdrenoAccelerator.cpp')]

for source in sources:
    recipe = c_recipe if source.suffix == '.c' else cxx_recipe
    obj = out / (source.stem + ('.kit.o' if source.suffix == '.c' else '.o'))
    command, i = [], 0
    while i < len(recipe['arguments']):
        value = recipe['arguments'][i]
        if value == recipe['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(obj)]
            i += 1
        elif value in ('-MF', '-MJ'):
            i += 1
        elif value == '-Xclang' and recipe['arguments'][i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W') and value not in ('-MD', '-MP'):
            command.append(value)
        i += 1
    command += [
        '-I', str(ROOT / 'kits/fuxi'),
        '-I', str(ROOT / 'kits/Sm8550Platform'),
        '-I', str(ROOT / 'kits/AdrenoFirmware'),
        '-I', str(ROOT / 'build/sheng-gmu'),
        '-I', str(ROOT / 'build/sheng-gpu-smmu'),
        '-I', str(ROOT / 'kits/AdrenoPM4'),
        '-I', str(ROOT / 'kits/ArmSmmu4K'),
        '-I', str(ROOT / '.cache/xnu-work/osfmk'),
        '-DNATIVE_GPU_BUILD_ID=0x' + trace_id + 'ULL',
        '-I', str(staged),
        '-I', str(ROOT / 'build/adreno740/include'),
        '-Oz',
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter', '-Wno-incompatible-sysroot', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
    ]
    result = subprocess.run(command, cwd=recipe['directory'], capture_output=True, text=True)
    if result.returncode:
        sys.exit(str(source) + ':\n' + result.stderr[-2500:])
    objects.append(obj)

# GMU, SQE, and Xiaomi 13 TrustZone-signed ZAP firmware are extracted automatically from the official
# Xiaomi 13 HyperOS ROM into .cache/firmware/fuxi/ (with fallback to fetch-adreno-inputs.py / FUXI_A740_ZAP_MBN).
pins = json.loads((ROOT / 'scripts/data/adreno-inputs.json').read_text())['firmware']['files']


def resolve_fw(candidates):
    for p in candidates:
        if p and Path(p).is_file():
            return Path(p).resolve()
    return Path(candidates[0])


fuxi_fw_dirs = [DEVICE / '.cache/firmware/fuxi', ROOT / '.cache/firmware/fuxi']
sheng_gpu = ROOT / '.cache/firmware/sheng-gpu'
zap_env = os.environ.get('FUXI_A740_ZAP_MBN')
zap_path = resolve_fw([
    Path(zap_env).expanduser() if zap_env else None,
    *(d / 'a740_zap.mbn' for d in fuxi_fw_dirs),
    DEVICE / '.cache/firmware/fuxi-gpu/a740_zap.mbn',
    ROOT / '.cache/firmware/fuxi-gpu/a740_zap.mbn',
])
gmu_path = resolve_fw([
    sheng_gpu / 'qcom/gmu_gen70200.bin',
    *(d / 'gmu_gen70200.bin' for d in fuxi_fw_dirs),
])
sqe_path = resolve_fw([
    sheng_gpu / 'qcom/a740_sqe.fw',
    *(d / 'a740_sqe.fw' for d in fuxi_fw_dirs),
])

embedded = [
    ('_native_adreno_firmware_image', gmu_path,
     pins['qcom/gmu_gen70200.bin']['bytes'], {pins['qcom/gmu_gen70200.bin']['sha256']}, 'qcom/gmu_gen70200.bin'),
    ('_native_adreno_sqe_firmware_image', sqe_path,
     pins['qcom/a740_sqe.fw']['bytes'], {pins['qcom/a740_sqe.fw']['sha256']}, 'qcom/a740_sqe.fw'),
    ('_native_adreno_zap_image', zap_path,
     FUXI_ZAP_BYTES, FUXI_ZAP_SHA256S, 'fuxi/a740_zap.mbn'),
]
assembly = ['.section __DATA_CONST,__const']
for label, path, expected_bytes, expected_shas, desc in embedded:
    blob = path.read_bytes() if path.is_file() else b''
    actual_sha = hashlib.sha256(blob).hexdigest() if blob else '<missing>'
    if len(blob) != expected_bytes or actual_sha not in expected_shas:
        sys.exit(f'firmware {desc} at {path} is missing or does not match its pin '
                 f'(got {len(blob)} bytes sha256={actual_sha}, want {expected_bytes} bytes sha256 in {sorted(expected_shas)})')
    assembly += [
        '.p2align 12', '.globl ' + label, label + ':', '.incbin ' + json.dumps(str(path)), label + '_end:',
        '.p2align 3', '.globl ' + label + '_size', label + '_size:', '.quad ' + label + '_end-' + label,
    ]
(out / 'firmware.S').write_text('\n'.join(assembly) + '\n')
subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-Wno-incompatible-sysroot', '-c', out / 'firmware.S',
                '-o', out / 'firmware.o'], check=True)
objects.append(out / 'firmware.o')

archive = out / 'libAdreno740.a'
subprocess.run(['xcrun', 'ar', 'rcs', archive, *objects], check=True)
defined = subprocess.run(['xcrun', 'nm', '-g', archive], capture_output=True, text=True).stdout
missing = [s for s in (
    '_ShengGmuColdStart', '_ShengGmuBuildStartup',
    '_ShengGmuCommandDbInputs', '_AdrenoFirmwarePlanGmu',
    '_ArmSmmu4KAttachStreams', '_ArmSmmu4KBindMmio', '_AdrenoPM4Type7',
    '_NativeAdrenoGmuContextBringup',
) if (' T ' + s) not in defined and (' S ' + s) not in defined]
if missing:
    sys.exit('Required kit definitions absent: ' + ', '.join(missing))
print('PASS: %d fuxi Adreno 740 kit objects archived (with fuxi TZ-signed a740_zap.mbn) and all required symbols present'
      % len(objects))
