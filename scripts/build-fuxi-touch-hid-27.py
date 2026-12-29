#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build build/fuxi-touch-hid/libFuxiTouchHid.a for Xiaomi 13 (fuxi) on V57AP iOS 27 (24A446).

Pure-kernel board driver archive combining all Xiaomi 13 (fuxi, SM8550) subsystems:
  - ShengHidInput (NativeHidInput) + FuxiHidButtons + QcomQshSensors (QcomQshSensorDevice + QcomQshAlsHidService)
    compiled against pinned public IOHIDFamily headers and PAC-verified against V57AP 24A446 fixtures
  - FuxiFtsTouch (ST FingerTip FTM5 over QUP1 SE4 SPI + Tap-to-Wake) + QcomGeniSpi
  - QcomDsiDcsDisplay (Samsung E6 locked 120 Hz + DPU 9.0 UBWC 4.0 + QSEED4 + HW TE VBlank + AppleARMBacklight)
  - NativeIOA2Audio (IOAudio2Device v57ap) + QcomCs35l41Audio + QcomPmicHaptics (Actuator) + ADSP AudioReach
  - FuxiCamera (Titan 780 CAMSS + IMX800/OV32C) + FuxiVirtualUvc (IOUSBHostFamily UVC 1.1) + QcomPmicFlash
  - QcomSdx70Baseband (SDX70 MPSS + IPA v5.5 + CommCenter + GNSS LOC) + ModemProbe
  - AppleAuthStore opt-in kernel FairPlayPager (/dev/unixnu_fp + text_crypter_create)
  - QcomIris (AV1/VP9/H.264/HEVC decode + H.264/HEVC encode + heap tables)
  - Ath12kWifi (WCN7850 + AWDL) + QcaBluetooth (WCN7850 HCI)
  - ShengBattery + ShengPowerPolicy + ShengScm + FuxiSleep
"""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

ROOT = Path.cwd().resolve()
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))

from kernel_target import ARCH, IOS_VERSION, TRIPLE

BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or BUILD != '24A446':
    raise SystemExit(f'fuxi touch+HID builder supports arm64e iOS 27 (24A446), got {ARCH} {IOS_VERSION} {BUILD}')

OUT = ROOT / 'build/fuxi-touch-hid'
OUT.mkdir(parents=True, exist_ok=True)
OBJ = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'

HID_ABI_PATH = Path(__file__).resolve().with_name('hid-device-24A446-v57ap.json')
HID_EVENT_ABI_PATH = Path(__file__).resolve().with_name('hid-event-service-24A446-v57ap.json')
LD_ABI_PATH = Path(__file__).resolve().with_name('legacy-display-24A446-v57ap.json')
hid_abi = json.loads(HID_ABI_PATH.read_text())
hid_event_abi = json.loads(HID_EVENT_ABI_PATH.read_text())
ld_abi = json.loads(LD_ABI_PATH.read_text())

PURE_TARGET = int(ld_abi['pure_target'], 16)


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=600, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def resolve_driver(name, env_var=None):
    if env_var and os.environ.get(env_var):
        return Path(os.environ[env_var]).resolve()
    for base in (DEVICE / 'drivers' / name, ROOT / 'drivers' / name, ROOT / 'refer' / name):
        if base.is_dir():
            return base.resolve()
    return (DEVICE / 'drivers' / name).resolve()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)

    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


def macho(data):
    """Load commands, segments and sections of an arm64e relocatable object."""
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64e Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    """[(symbol, signed word)] of the first count entries of vtable name (authenticated pointer relocations)."""
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (
                            found[bits & 0xffffff][0],
                            struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0],
                        )
    return [entries.get(va + 16 + i * 8) for i in range(count)]


def compile_from_record(rec, src, dst, extra=(), is_cpp=True, emit_asm=False, force_cxx=False):
    cmd, args, i = [], rec['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rec['file']:
            if force_cxx and '-xc++' not in cmd:
                cmd += ['-x', 'c++']
            cmd.append(str(src))
        elif emit_asm and value == '-c':
            cmd.append('-S')
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and i + 1 < len(args) and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Oz', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-mgeneral-regs-only']
    if is_cpp or force_cxx:
        cmd += ['-Wno-c99-designator', '-Wno-reorder-init-list',
                '-Wno-deprecated-enum-enum-conversion', '-Wno-unnecessary-virtual-specifier']
    cmd += ['-I', str(ROOT / '.cache/xnu-work/osfmk'), *[str(x) for x in extra]]
    run(cmd, cwd=rec['directory'])


def strip_mod_init(llvm, src_obj, dst_obj, stem_file):
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         f'--globalize-symbol=__GLOBAL__sub_I_{stem_file}', src_obj, dst_obj])


def bind_hid_abi_multi(obj_vtable_pairs, abi, base_token, data_syms, stem_prefix, ios_sdk, skip_syms=()):
    """Verify PAC vtable slots across one or more objects for a single IOHIDFamily base class."""
    slide = int(abi['collection_slide'], 16)
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    pure = {i for i, (t, _) in enumerate(slots) if t == PURE_TARGET}
    bindings = {n: int(v, 16) + slide for n, v in abi['bindings'].items()}
    by_diversity = {}
    for i, (_, d) in enumerate(slots):
        by_diversity.setdefault(d, []).append(i)

    slot_of = {}
    parsed = []
    for obj_path, expected_vt in obj_vtable_pairs:
        raw = obj_path.read_bytes()
        found = object_symbols(raw)
        vtables = [n for n, _, k in found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
        require(expected_vt in vtables, f'expected {expected_vt} in {obj_path.name}, found {vtables}')
        for i, entry in enumerate(object_vtable(raw, found, expected_vt, len(slots))):
            if entry and base_token in entry[0]:
                require(slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: consistent slot across vtables')
        parsed.append((obj_path, expected_vt, raw, found))

    for obj_path, expected_vt, raw, found in parsed:
        for name in sorted({n for n, _, k in found if k == 1 and base_token in n} - set(bindings)):
            if name in slot_of:
                slot = slot_of[name]
            else:
                matches = by_diversity.get(discriminator(name[1:]), [])
                require(len(matches) == 1, f'{name}: one original {base_token} slot with its discriminator')
                slot = matches[0]
            require(slot not in pure, f'{name}: not an abstract original slot')
            bindings[name] = slots[slot][0] + slide

    for obj_path, expected_vt, raw, found in parsed:
        entries = object_vtable(raw, found, expected_vt, len(slots))
        require(all(entries), f'{expected_vt}: at least {len(slots)} {base_token} entries')
        for i, (name, word) in enumerate(entries):
            require(
                word >> 63 and (word >> 48) & 1 and ((word >> 49) & 3) == 0 and ((word >> 32) & 0xffff) == slots[i][1],
                f'{expected_vt} slot {i} ({name}) signed with original diversity {slots[i][1]:#x}',
            )
            if base_token in name:
                require(bindings.get(name) == slots[i][0] + slide,
                        f'{expected_vt} slot {i} ({name}) matches original entry')

    asm_text, asm_addresses = '.text\n.p2align 2\n', ''
    skip_set = set(skip_syms)
    for name, va in sorted(bindings.items()):
        if name in skip_set:
            continue
        if name in data_syms:
            asm_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            asm_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            asm_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (OUT / f'{stem_prefix}-bindings.S').write_text(asm_text)
    (OUT / f'{stem_prefix}-addresses.S').write_text(asm_addresses)
    objs = []
    for suffix in ('bindings', 'addresses'):
        stem = f'{stem_prefix}-{suffix}'
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', ios_sdk, '-c', OUT / (stem + '.S'), '-o', OUT / (stem + '.o')])
        objs.append(OUT / (stem + '.o'))
    return bindings, slots, objs


def main():
    cxx_rec = json.loads((OBJ / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
    c_rec = json.loads((OBJ / 'osfmk/DEVELOPMENT/startup.o.json').read_text().strip().rstrip(','))
    bsd_rec = json.loads((OBJ / 'bsd/DEVELOPMENT/kern_exec.o.json').read_text().strip().rstrip(','))

    pkg = DEVICE / 'package'
    plat = ROOT / 'kits/Sm8550Platform'
    hid_refer = (ROOT / 'refer/IOHIDFamily').resolve()
    fts_dir = resolve_driver('FuxiFtsTouch')
    sheng_hid_dir = resolve_driver('ShengHidInput')
    geni_spi_dir = (ROOT / 'drivers/QcomGeniSpi').resolve()
    dsi_dir = resolve_driver('QcomDsiDcsDisplay')
    ioa2_dir = resolve_driver('NativeIOA2Audio', 'NATIVE_IOA2_AUDIO_DIR')
    cs35_dir = resolve_driver('QcomCs35l41Audio')
    haptics_dir = resolve_driver('QcomPmicHaptics')
    flash_dir = resolve_driver('QcomPmicFlash')
    qsh_dir = resolve_driver('QcomQshSensors')
    cam_dir = resolve_driver('FuxiCamera', 'FUXI_CAMERA_DIR')
    sdx70_dir = resolve_driver('QcomSdx70Baseband')
    auth_dir = resolve_driver('AppleAuthStore')
    iris_dir = resolve_driver('QcomIris', 'QCOM_IRIS_DIR')
    wifi_dir = resolve_driver('Ath12kWifi', 'ATH12K_WIFI_DIR')
    qbt_dir = resolve_driver('QcaBluetooth', 'QCA_BLUETOOTH_DIR')

    for p, label in (
        (hid_refer / 'IOHIDFamily/IOHIDDevice.h', 'refer/IOHIDFamily'),
        (fts_dir / 'FtsProtocol.c', 'drivers/FuxiFtsTouch'),
        (sheng_hid_dir / 'NativeHidInput.cpp', 'drivers/ShengHidInput'),
        (geni_spi_dir / 'GeniSpi.c', 'drivers/QcomGeniSpi'),
        (dsi_dir / 'src/QcomDpu9FuxiScanout.cpp', 'drivers/QcomDsiDcsDisplay'),
        (ioa2_dir / 'src/NativeIOA2Audio.cpp', 'drivers/NativeIOA2Audio'),
        (ioa2_dir / 'abi/ios27-24A446-v57ap/IOAudio2Bindings.S', 'drivers/NativeIOA2Audio v57ap ABI'),
        (cs35_dir / 'src/QcomCs35l41.c', 'drivers/QcomCs35l41Audio'),
        (haptics_dir / 'FuxiHapticsProbe.cpp', 'drivers/QcomPmicHaptics'),
        (flash_dir / 'FuxiFlashProbe.cpp', 'drivers/QcomPmicFlash'),
        (qsh_dir / 'QcomQshHidService.cpp', 'drivers/QcomQshSensors'),
        (cam_dir / 'kernel/QcomCameraDarwin.cpp', 'drivers/FuxiCamera'),
        (cam_dir / 'kernel/FuxiAppleH16CamIn.cpp', 'drivers/FuxiCamera'),
        (sdx70_dir / 'transport/QcomSdx70Mpss.cpp', 'drivers/QcomSdx70Baseband'),
        (auth_dir / 'kernel-pager/FairPlayPager.c', 'drivers/AppleAuthStore'),
        (iris_dir / 'include/QcomIrisDevice.h', 'drivers/QcomIris'),
        (wifi_dir / 'include/nw_abi.h', 'drivers/Ath12kWifi'),
        (qbt_dir / 'include/qbt.h', 'drivers/QcaBluetooth'),
    ):
        require(p.is_file(), f'missing required source {p} ({label})')

    macos_sdk = Path(run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip())
    ios_sdk = Path(run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip())
    llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'

    # 1. Stage public IOHIDFamily headers + TargetConditionals + IOHIDEventTypes.h (for IOHIDEvent::ambientLightSensorEvent).
    include = OUT / 'headers/include'
    if include.exists():
        shutil.rmtree(include)
    for src_dir, rel in (
        (hid_refer / 'IOHIDFamily', 'IOKit/hid'),
        (hid_refer / 'IOHIDSystem/IOKit/hidsystem', 'IOKit/hidsystem'),
    ):
        dst_dir = include / rel
        dst_dir.mkdir(parents=True, exist_ok=True)
        for h in sorted(src_dir.glob('*.h')):
            shutil.copyfile(h, dst_dir / h.name)
    shutil.copyfile(macos_sdk / 'usr/include/TargetConditionals.h', include / 'TargetConditionals.h')
    (include / 'IOKit/hid/IOHIDEventTypes.h').write_text(
        '#ifndef _IOKIT_HID_IOHIDEVENTTYPES_H\n'
        '#define _IOKIT_HID_IOHIDEVENTTYPES_H\n'
        '#include <stdint.h>\n'
        'typedef uint32_t IOHIDEventType;\n'
        'typedef uint32_t IOHIDEventField;\n'
        'typedef uint32_t IOHIDEventOptionBits;\n'
        'typedef uint8_t IOHIDEventPhaseBits;\n'
        'typedef uint32_t IOHIDEventTimestampType;\n'
        'typedef uint32_t IOHIDBiometricEventType;\n'
        'typedef uint32_t IOHIDDigitizerTransducerType;\n'
        'typedef uint32_t IOHIDUnicodeEncodingType;\n'
        'typedef uint32_t IOHIDGenericGestureType;\n'
        'typedef uint32_t IOHIDMotionType;\n'
        'typedef uint32_t IOHIDMotionPath;\n'
        'typedef uint32_t IOHIDPowerType;\n'
        'typedef uint32_t IOHIDPowerSubType;\n'
        'typedef uint32_t IOHIDProximityDetectionMask;\n'
        'typedef double IOHIDDouble;\n'
        'typedef double IOHIDFloat;\n'
        'enum {\n'
        '    kIOHIDEventTypeNULL = 0,\n'
        '    kIOHIDEventTypeAmbientLightSensor = 12,\n'
        '    kIOHIDEventTypeTemperature = 15,\n'
        '};\n'
        'enum {\n'
        '    kIOHIDEventOptionNone = 0,\n'
        '    kIOHIDEventOptionContinuousTime = (1u << 23),\n'
        '};\n'
        '#endif\n'
    )
    sdk_kernel = macos_sdk / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'

    # 2. Pure-kernel HID stack: NativeHidInput (digitizer) + FuxiHidButtons + QcomQshHidService (sensors + ALS).
    #    Only touch-edge geometry is tuned for Xiaomi 13 (1080x2400 @3x portrait); zero inline sensor hacks.
    nhi_src_text = (sheng_hid_dir / 'NativeHidInput.cpp').read_text()
    old_edge = 'static const int32_t kEdgeX=48*65536/3048,kEdgeY=48*65536/2032;'
    new_edge = 'static const int32_t kEdgeX=72*65536/1080,kEdgeY=96*65536/2400;'
    require(old_edge in nhi_src_text, 'NativeHidInput.cpp missing expected kEdgeX/kEdgeY line')
    staged_nhi = OUT / 'NativeHidInput.cpp'
    staged_nhi.write_text(nhi_src_text.replace(old_edge, new_edge, 1))

    hid_inc = ['-DNATIVE_HID_SOURCE_API=1', '-Wno-deprecated-declarations', '-I', include, '-idirafter', sdk_kernel]
    nhi_obj = OUT / 'NativeHidInput.o'
    compile_from_record(cxx_rec, staged_nhi, nhi_obj, extra=hid_inc, is_cpp=True)

    btn_obj = OUT / 'FuxiHidButtons.o'
    compile_from_record(cxx_rec, pkg / 'FuxiHidButtons.cpp', btn_obj, extra=hid_inc, is_cpp=True)

    therm_obj = OUT / 'FuxiHidThermal.o'
    compile_from_record(cxx_rec, pkg / 'FuxiHidThermal.cpp', therm_obj, extra=[*hid_inc, '-I', pkg], is_cpp=True)

    qsh_hid_obj = OUT / 'QcomQshHidService.o'
    compile_from_record(
        cxx_rec,
        qsh_dir / 'QcomQshHidService.cpp',
        qsh_hid_obj,
        extra=[*hid_inc, '-I', qsh_dir, '-I', plat / 'sensors', '-I', pkg],
        is_cpp=True,
    )

    hid_bindings, hid_slots, hid_bind_objs = bind_hid_abi_multi(
        [(nhi_obj, '__ZTV14NativeHidInput'), (qsh_hid_obj, '__ZTV19QcomQshSensorDevice')],
        hid_abi,
        '11IOHIDDevice',
        {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'},
        'hid',
        ios_sdk,
    )
    hid_event_bindings, hid_event_slots, hid_event_bind_objs = bind_hid_abi_multi(
        [
            (btn_obj, '__ZTV14FuxiHidButtons'),
            (therm_obj, '__ZTV14FuxiHidThermal'),
            (qsh_hid_obj, '__ZTV20QcomQshAlsHidService'),
        ],
        hid_event_abi,
        '17IOHIDEventService',
        {'__ZN17IOHIDEventService10gMetaClassE', '__ZTV17IOHIDEventService'},
        'hid-event',
        ios_sdk,
        skip_syms=set(hid_bindings),
    )

    hid_late = OUT / 'NativeHidInput.late.o'
    btn_late = OUT / 'FuxiHidButtons.late.o'
    therm_late = OUT / 'FuxiHidThermal.late.o'
    qsh_hid_late = OUT / 'QcomQshHidService.late.o'
    strip_mod_init(llvm, nhi_obj, hid_late, 'NativeHidInput.cpp')
    strip_mod_init(llvm, btn_obj, btn_late, 'FuxiHidButtons.cpp')
    strip_mod_init(llvm, therm_obj, therm_late, 'FuxiHidThermal.cpp')
    strip_mod_init(llvm, qsh_hid_obj, qsh_hid_late, 'QcomQshHidService.cpp')

    # 3. Core board probes, sleep, power policy, SCM, touch, haptics, flash.
    core_objects = [
        hid_late, *hid_bind_objs,
        btn_late, therm_late, qsh_hid_late, *hid_event_bind_objs,
    ]
    touch_inc = ['-I', pkg, '-I', fts_dir, '-I', geni_spi_dir]
    pmic_inc = ['-I', pkg, '-I', plat, '-I', plat / 'pmic']
    compile_from_record(cxx_rec, pkg / 'HidInputProbe.cpp', OUT / 'HidInputProbe.o', extra=['-I', pkg], is_cpp=True)
    compile_from_record(cxx_rec, fts_dir / 'FuxiTouchProbe.cpp', OUT / 'FuxiTouchProbe.o', extra=touch_inc, is_cpp=True)
    compile_from_record(cxx_rec, pkg / 'FuxiButtonProbe.cpp', OUT / 'FuxiButtonProbe.o', extra=['-I', pkg], is_cpp=True)
    compile_from_record(cxx_rec, haptics_dir / 'FuxiHapticsProbe.cpp', OUT / 'FuxiHapticsProbe.o',
                        extra=[*pmic_inc, '-I', haptics_dir], is_cpp=True)
    compile_from_record(cxx_rec, flash_dir / 'FuxiFlashProbe.cpp', OUT / 'FuxiFlashProbe.o',
                        extra=[*pmic_inc, '-I', flash_dir], is_cpp=True)
    compile_from_record(cxx_rec, flash_dir / 'QcomPmicFlashService.cpp', OUT / 'QcomPmicFlashService.o',
                        extra=[*pmic_inc, '-I', flash_dir], is_cpp=True)
    strip_mod_init(llvm, OUT / 'QcomPmicFlashService.o', OUT / 'QcomPmicFlashService.late.o',
                   'QcomPmicFlashService.cpp')
    compile_from_record(bsd_rec, flash_dir / 'QcomPmicFlashSysctl.c', OUT / 'QcomPmicFlashSysctl.o',
                        extra=['-I', flash_dir], is_cpp=False)
    compile_from_record(cxx_rec, pkg / 'FuxiSleep.cpp', OUT / 'FuxiSleep.o',
                        extra=['-I', pkg, '-I', fts_dir, '-I', ROOT / 'drivers/ArmCpu'], is_cpp=True)
    compile_from_record(cxx_rec, pkg / 'ShengPowerPolicy.cpp', OUT / 'ShengPowerPolicy.o',
                        extra=['-I', pkg], is_cpp=True)
    compile_from_record(c_rec, pkg / 'ShengScm.c', OUT / 'ShengScm.o', extra=['-I', pkg], is_cpp=False)
    core_objects += [
        OUT / 'HidInputProbe.o', OUT / 'FuxiTouchProbe.o', OUT / 'FuxiButtonProbe.o',
        OUT / 'FuxiHapticsProbe.o', OUT / 'FuxiFlashProbe.o', OUT / 'QcomPmicFlashService.late.o',
        OUT / 'QcomPmicFlashSysctl.o', OUT / 'FuxiSleep.o',
        OUT / 'ShengPowerPolicy.o', OUT / 'ShengScm.o',
    ]
    for src in (fts_dir / 'FtsProtocol.c', fts_dir / 'FtsTouchCore.c', geni_spi_dir / 'GeniSpi.c', pkg / 'QcomRpmh.c'):
        dst = OUT / (src.stem + '.o')
        compile_from_record(c_rec, src, dst, extra=touch_inc, is_cpp=False)
        core_objects.append(dst)

    # 4. QcomDsiDcsDisplay: Samsung E6 locked 120 Hz + DPU 9.0 UBWC 4.0 + QSEED4 + HW TE VBlank + Backlight.
    dsi_out = OUT / 'qcom-dsi-dcs'
    dsi_out.mkdir(parents=True, exist_ok=True)
    gop_dir = resolve_driver('GopFramebuffer')
    dsi_inc = ['-I', dsi_dir / 'include', '-I', gop_dir, '-I', plat, '-I', pkg]
    compile_from_record(cxx_rec, dsi_dir / 'src/QcomDpu9FuxiScanout.cpp', dsi_out / 'QcomDpu9FuxiScanout.o',
                        extra=dsi_inc, is_cpp=True)
    compile_from_record(cxx_rec, dsi_dir / 'src/QcomDsiBacklight.cpp', dsi_out / 'QcomDsiBacklight.o',
                        extra=dsi_inc, is_cpp=True)
    strip_mod_init(llvm, dsi_out / 'QcomDsiBacklight.o', dsi_out / 'QcomDsiBacklight.late.o', 'QcomDsiBacklight.cpp')
    # QcomDsiCmdDma.c and QcomDpu9CmdVblank.c use IODeviceMemory::withRange under KERNEL; compile as C++ with extern "C" headers.
    compile_from_record(cxx_rec, dsi_dir / 'src/QcomDsiCmdDma.c', dsi_out / 'QcomDsiCmdDma.o',
                        extra=dsi_inc, is_cpp=True, force_cxx=True)
    compile_from_record(cxx_rec, dsi_dir / 'src/QcomDpu9CmdVblank.c', dsi_out / 'QcomDpu9CmdVblank.o',
                        extra=dsi_inc, is_cpp=True, force_cxx=True)
    compile_from_record(c_rec, dsi_dir / 'src/QcomSamsungE6Panel.c', dsi_out / 'QcomSamsungE6Panel.o',
                        extra=['-I', dsi_dir / 'include'], is_cpp=False)
    dsi_objects = [
        dsi_out / 'QcomDpu9FuxiScanout.o',
        dsi_out / 'QcomDsiBacklight.late.o',
        dsi_out / 'QcomDsiCmdDma.o',
        dsi_out / 'QcomDpu9CmdVblank.o',
        dsi_out / 'QcomSamsungE6Panel.o',
    ]

    # 5. Pure-kernel Audio & Haptics: NativeIOA2Audio (V57AP) + QcomCs35l41Audio + AudioProbe.
    ioa2_out = OUT / 'native-ioa2-audio'
    ioa2_out.mkdir(parents=True, exist_ok=True)
    compile_from_record(c_rec, ioa2_dir / 'src/NativeIOA2Core.c', ioa2_out / 'NativeIOA2Core.o',
                        extra=['-I', ioa2_dir / 'include'], is_cpp=False)
    compile_from_record(cxx_rec, ioa2_dir / 'src/NativeIOA2Audio.cpp', ioa2_out / 'NativeIOA2Audio.raw.s',
                        extra=['-I', ioa2_dir / 'include'], is_cpp=True, emit_asm=True)
    patch_cmd = [
        sys.executable, str(ioa2_dir / 'scripts/patch_ioa2_asm.py'),
        '--abi', 'ios27-24A446-v57ap',
        '--in', str(ioa2_out / 'NativeIOA2Audio.raw.s'),
        '--out', str(ioa2_out / 'NativeIOA2Audio.s'),
    ]
    kc_env = os.environ.get('UNIXNU_KERNELCACHE_DECOMPRESSED')
    if kc_env and Path(kc_env).is_file():
        patch_cmd += ['--kernelcache', kc_env]
    run(patch_cmd)
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', ios_sdk, '-c',
         ioa2_out / 'NativeIOA2Audio.s', '-o', ioa2_out / 'NativeIOA2Audio.late.o'])
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', ios_sdk, '-c',
         ioa2_dir / 'abi/ios27-24A446-v57ap/IOAudio2Bindings.S', '-o', ioa2_out / 'IOAudio2Bindings.o'])
    compile_from_record(c_rec, cs35_dir / 'src/QcomCs35l41.c', ioa2_out / 'QcomCs35l41.o',
                        extra=['-I', cs35_dir / 'include'], is_cpp=False)
    compile_from_record(c_rec, cs35_dir / 'src/QcomFuxiAudioRt.c', ioa2_out / 'QcomFuxiAudioRt.o',
                        extra=['-I', cs35_dir / 'include'], is_cpp=False)
    audio_inc = [
        '-I', pkg, '-I', ioa2_dir / 'include', '-I', cs35_dir / 'include',
        '-I', haptics_dir, '-I', sdx70_dir / 'include', '-Wno-error', '-w',
    ]
    compile_from_record(cxx_rec, pkg / 'AudioProbe.cpp', OUT / 'AudioProbe.o', extra=audio_inc, is_cpp=True)
    audio_objects = [
        ioa2_out / 'NativeIOA2Core.o',
        ioa2_out / 'NativeIOA2Audio.late.o',
        ioa2_out / 'IOAudio2Bindings.o',
        ioa2_out / 'QcomCs35l41.o',
        ioa2_out / 'QcomFuxiAudioRt.o',
        OUT / 'AudioProbe.o',
    ]

    # 6. Pure-kernel Camera: FuxiCamera (Titan 780 CAMSS + IMX800/OV32C) + FuxiVirtualUvc (V57AP IOUSBHostFamily).
    cam_out = OUT / 'fuxi-camera'
    cam_out.mkdir(parents=True, exist_ok=True)
    cam_objects = [
        Path(line.split(' ', 1)[1])
        for line in run([sys.executable, str(DEVICE / 'scripts/build-fuxi-camera.py'),
                         str(cam_dir), str(cam_out / 'c'), '--tree', str(ROOT)], text=True).splitlines()
        if line.startswith('OBJ ')
    ]
    cam_inc = ['-I', pkg, '-I', cam_dir / 'include', '-I', cam_dir / 'kernel', '-Wno-error', '-w']
    compile_from_record(cxx_rec, cam_dir / 'kernel/QcomCameraDarwin.cpp', cam_out / 'QcomCameraDarwin.o',
                        extra=cam_inc, is_cpp=True)
    compile_from_record(cxx_rec, cam_dir / 'kernel/FuxiAppleH16CamIn.cpp', cam_out / 'FuxiAppleH16CamIn.o',
                        extra=cam_inc, is_cpp=True)
    strip_mod_init(llvm, cam_out / 'FuxiAppleH16CamIn.o', cam_out / 'FuxiAppleH16CamIn.late.o',
                   'FuxiAppleH16CamIn.cpp')
    compile_from_record(cxx_rec, pkg / 'CameraProbe.cpp', cam_out / 'CameraProbe.o', extra=cam_inc, is_cpp=True)
    cam_objects += [
        cam_out / 'QcomCameraDarwin.o',
        cam_out / 'FuxiAppleH16CamIn.late.o',
        cam_out / 'CameraProbe.o',
    ]
    uvc_spec = importlib.util.spec_from_file_location('build_fuxi_uvc', DEVICE / 'scripts/build-fuxi-uvc.py')
    uvc_mod = importlib.util.module_from_spec(uvc_spec)
    uvc_spec.loader.exec_module(uvc_mod)
    cam_objects += uvc_mod.build_virtual_uvc(
        DEVICE, ROOT, cam_dir, hid_abi['kernelcache_sha256'],
        lambda src, dst, extra=(): compile_from_record(cxx_rec, src, dst, extra=extra, is_cpp=True),
        TRIPLE, ios_sdk, llvm, int(ld_abi['collection_slide'], 16),
        object_symbols, object_vtable, discriminator, require,
    )

    # 7. Pure-kernel QcomQshSensors (ADSP/SSC QSH FastRPC + QRTR + AppleSPU 'ashd' + real Compass).
    qsh_out = OUT / 'qcom-qsh-sensors'
    qsh_out.mkdir(parents=True, exist_ok=True)
    qsh_inc = ['-I', pkg, '-I', qsh_dir, '-I', plat / 'sensors', '-Wno-error', '-w']
    compile_from_record(cxx_rec, qsh_dir / 'FuxiSensorsRpc.cpp', qsh_out / 'FuxiSensorsRpc.o', extra=qsh_inc, is_cpp=True)
    compile_from_record(cxx_rec, qsh_dir / 'FuxiSpuClient.cpp', qsh_out / 'FuxiSpuClient.o', extra=qsh_inc, is_cpp=True)
    strip_mod_init(llvm, qsh_out / 'FuxiSpuClient.o', qsh_out / 'FuxiSpuClient.late.o', 'FuxiSpuClient.cpp')
    compile_from_record(bsd_rec, qsh_dir / 'fuxi_sensors.c', qsh_out / 'fuxi_sensors.o', extra=qsh_inc, is_cpp=False)
    qsh_objects = [qsh_out / 'FuxiSensorsRpc.o', qsh_out / 'FuxiSpuClient.late.o', qsh_out / 'fuxi_sensors.o']
    for name in (
        'SensorsRpc.c', 'SensorsPack.c', 'SensorsSsc.c', 'SensorsPb.c',
        'SensorsCore.c', 'SensorsFixed.c', 'SensorsOrient.c', 'SensorsHid.c',
        'SensorsCompass.c', 'FuxiSensorsHidLog.c',
    ):
        dst = qsh_out / (Path(name).stem + '.o')
        compile_from_record(c_rec, qsh_dir / name, dst, extra=qsh_inc, is_cpp=False)
        qsh_objects.append(dst)

    # 8. Pure-kernel QcomSdx70Baseband (SDX70 MPSS + IPA v5.5 + CommCenter + GNSS LOC) + ModemProbe.
    bb_out = OUT / 'qcom-sdx70-baseband'
    bb_out.mkdir(parents=True, exist_ok=True)
    bb_inc = [
        '-DCBS_CHIP_ID=0x001F30E1u',
        '-I', sdx70_dir / 'include', '-I', sdx70_dir / 'transport',
        '-I', sdx70_dir / 'ipa', '-I', sdx70_dir / 'commcenter', '-I', sdx70_dir / 'ims',
        '-I', pkg, '-I', ROOT / 'kits/ArmSmmu4K', '-Wno-error', '-w',
    ]
    compile_from_record(cxx_rec, sdx70_dir / 'transport/QcomSdx70Mpss.cpp', bb_out / 'QcomSdx70Mpss.o',
                        extra=bb_inc, is_cpp=True)
    compile_from_record(cxx_rec, sdx70_dir / 'commcenter/coachz_baseband.cpp', bb_out / 'coachz_baseband.o',
                        extra=bb_inc, is_cpp=True)
    strip_mod_init(llvm, bb_out / 'coachz_baseband.o', bb_out / 'coachz_baseband.late.o', 'coachz_baseband.cpp')
    compile_from_record(cxx_rec, pkg / 'ModemProbe.cpp', bb_out / 'ModemProbe.o', extra=bb_inc, is_cpp=True)
    bb_objects = [bb_out / 'QcomSdx70Mpss.o', bb_out / 'coachz_baseband.late.o', bb_out / 'ModemProbe.o']
    for src in (
        sdx70_dir / 'transport/QcomQrtr.c',
        sdx70_dir / 'transport/QcomRmtfs.c',
        sdx70_dir / 'transport/QcomTftp.c',
        sdx70_dir / 'ipa/QcomIpaSmmu.c',
    ):
        dst = bb_out / ('sdx70_' + src.stem + '.o')
        compile_from_record(c_rec, src, dst, extra=[*bb_inc, '-DKERNEL=1'], is_cpp=False)
        bb_objects.append(dst)

    # 9. AppleAuthStore opt-in kernel FairPlayPager (/dev/unixnu_fp + text_crypter_create).
    compile_from_record(bsd_rec, auth_dir / 'kernel-pager/FairPlayPager.c', OUT / 'FairPlayPager.o',
                        extra=['-I', auth_dir / 'kernel-pager', '-Wno-error', '-w'], is_cpp=False)
    fp_objects = [OUT / 'FairPlayPager.o']

    # 10. ADSP + Battery + Shared SM8550 IPC/Bus C cores.
    adsp_inc = ['-I', pkg, '-I', plat, '-I', plat / 'pmic', '-Wno-error', '-w']
    compile_from_record(cxx_rec, pkg / 'AdspProbe.cpp', OUT / 'AdspProbe.o', extra=adsp_inc, is_cpp=True)
    compile_from_record(cxx_rec, pkg / 'BatteryProbe.cpp', OUT / 'BatteryProbe.o', extra=adsp_inc, is_cpp=True)
    compile_from_record(cxx_rec, pkg / 'ShengBattery.cpp', OUT / 'ShengBattery.o', extra=adsp_inc, is_cpp=True)
    strip_mod_init(llvm, OUT / 'ShengBattery.o', OUT / 'ShengBattery.late.o', 'ShengBattery.cpp')
    compile_from_record(bsd_rec, pkg / 'AdspFirmware.c', OUT / 'AdspFirmware.o', extra=adsp_inc, is_cpp=False)
    adsp_battery_objects = [
        OUT / 'AdspProbe.o', OUT / 'BatteryProbe.o', OUT / 'ShengBattery.late.o', OUT / 'AdspFirmware.o',
    ]
    for src in (
        pkg / 'FatVolume.c',
        pkg / 'QcomGlink.c',
        pkg / 'QcomMdt.c',
        pkg / 'QcomQmp.c',
        pkg / 'QcomQrtr.c',
        pkg / 'QcomSmem.c',
        pkg / 'QcomSmp2p.c',
        pkg / 'ShengQrtr.c',
        pkg / 'ShengBattmgr.c',
        pkg / 'ShengChargeAuth.c',
        pkg / 'GeniI2c.c',
        pkg / 'ShengGpr.c',
        pkg / 'ShengAudioReach.c',
    ):
        dst = OUT / (src.stem + '.o')
        compile_from_record(c_rec, src, dst, extra=adsp_inc, is_cpp=False)
        adsp_battery_objects.append(dst)

    # 11. WiFi (Ath12kWifi + WCN7850 AWDL/AirDrop).
    wifi_inc = ['-I', pkg, '-I', wifi_dir / 'include', '-Wno-error', '-w']
    compile_from_record(cxx_rec, pkg / 'WifiProbe.cpp', OUT / 'WifiProbe.o', extra=wifi_inc, is_cpp=True)
    compile_from_record(cxx_rec, pkg / 'WifiNet.cpp', OUT / 'WifiNet.o', extra=wifi_inc, is_cpp=True)
    compile_from_record(cxx_rec, pkg / 'WifiAwdl.cpp', OUT / 'WifiAwdl.o', extra=wifi_inc, is_cpp=True)
    strip_mod_init(llvm, OUT / 'WifiNet.o', OUT / 'WifiNet.late.o', 'WifiNet.cpp')
    wifi_objects = [OUT / 'WifiProbe.o', OUT / 'WifiNet.late.o', OUT / 'WifiAwdl.o']
    for src in (pkg / 'MhiBoot.c', pkg / 'FuxiWifiGlue.c'):
        compile_from_record(c_rec, src, OUT / (src.stem + '.o'), extra=wifi_inc, is_cpp=False)
        wifi_objects.append(OUT / (src.stem + '.o'))
    wifi_objects += [
        Path(line.split(' ', 1)[1])
        for line in run([sys.executable, str(DEVICE / 'scripts/build-ath12k-wifi.py'),
                         str(wifi_dir), str(OUT / 'ath12k-wifi')], text=True).splitlines()
        if line.startswith('OBJ ')
    ]

    # 12. Video (QcomIris: AV1/VP9/H.264/HEVC decode + H.264/HEVC encode + heap tables).
    video_objects = [
        Path(line.split(' ', 1)[1])
        for line in run([sys.executable, str(DEVICE / 'scripts/build-qcom-iris.py'),
                         str(iris_dir), str(OUT / 'qcom-iris'), '--tree', str(ROOT)], text=True).splitlines()
        if line.startswith('OBJ ')
    ]
    for stem in ('Sm8550VideoCc', 'Sm8550AppsSmmu'):
        compile_from_record(c_rec, plat / (stem + '.c'), OUT / (stem + '.o'),
                            extra=['-I', plat, '-I', ROOT / 'kits/ArmSmmu4K'], is_cpp=False)
        video_objects.append(OUT / (stem + '.o'))
    iris_inc = [
        '-DQCOM_IRIS_ENABLE_ENCODER=1', '-DQCOM_IRIS_HEAP_TABLES=1',
        '-I', pkg, '-I', iris_dir / 'include', '-I', iris_dir / 'kernel', '-I', iris_dir / 'shim',
        '-I', iris_dir / 'deps/linux/drivers/media/platform/qcom/iris',
        '-I', plat, '-I', ROOT / 'kits/ArmSmmu4K',
    ]
    for src in (pkg / 'FuxiMmRails.cpp', pkg / 'VideoProbe.cpp', pkg / 'VideoToolboxProbe.cpp',
                iris_dir / 'kernel/IrisMedia.cpp', iris_dir / 'kernel/VtHost.cpp', iris_dir / 'kernel/VtParavirt.cpp'):
        compile_from_record(cxx_rec, src, OUT / (src.stem + '.o'), extra=iris_inc, is_cpp=True)
    strip_mod_init(llvm, OUT / 'VtParavirt.o', OUT / 'VtParavirt.late.o', 'VtParavirt.cpp')
    video_objects += [OUT / 'FuxiMmRails.o', OUT / 'VideoProbe.o', OUT / 'VideoToolboxProbe.o', OUT / 'IrisMedia.o',
                      OUT / 'VtHost.o', OUT / 'VtParavirt.late.o']

    # M2M scaler service (m2m=1): AppleM2ScalerCSCDriver's interface over the A740 (package/M2mShaders.h from scripts/m2m/).
    m2m_object = OUT / 'M2mScaler.o'
    compile_from_record(cxx_rec, pkg / 'M2mScaler.cpp', m2m_object, extra=['-I', pkg, '-I', resolve_driver('Adreno740')], is_cpp=True)

    # 13. Bluetooth (QcaBluetooth over QUP2 SE6 GENI UART14).
    bt_objects = [
        Path(line.split(' ', 1)[1])
        for line in run([sys.executable, str(DEVICE / 'scripts/build-qca-bluetooth.py'),
                         str(qbt_dir), str(OUT / 'qca-bluetooth'), '--tree', str(ROOT)], text=True).splitlines()
        if line.startswith('OBJ ')
    ]
    bt_inc = ['-I', pkg, '-I', qbt_dir / 'include', '-I', plat, '-I', ROOT / 'kits/ArmSmmu4K', '-Wno-error', '-w']
    compile_from_record(cxx_rec, pkg / 'BluetoothProbe.cpp', OUT / 'BluetoothProbe.o', extra=bt_inc, is_cpp=True)
    bt_objects.append(OUT / 'BluetoothProbe.o')

    archive = OUT / 'libFuxiTouchHid.a'
    archive.unlink(missing_ok=True)
    objects = [
        *core_objects,
        *dsi_objects,
        *audio_objects,
        *cam_objects,
        *qsh_objects,
        *bb_objects,
        *fp_objects,
        *adsp_battery_objects,
        *wifi_objects,
        *video_objects,
        m2m_object,
        *bt_objects,
    ]
    run(['xcrun', 'ar', 'rcs', archive, *objects])
    (OUT / 'build-report.json').write_text(json.dumps({
        'kernelcache_sha256': hid_abi['kernelcache_sha256'],
        'vtable': hid_abi['vtable'],
        'slots': len(hid_slots),
        'bindings': {n: hex(v) for n, v in sorted(hid_bindings.items())},
        'event_service_vtable': hid_event_abi['vtable'],
        'event_service_slots': len(hid_event_slots),
        'event_service_bindings': {n: hex(v) for n, v in sorted(hid_event_bindings.items())},
        'qcom_iris_encoder': True,
        'qcom_iris_heap_tables': True,
        'pure_kernel_audio': True,
        'pure_kernel_camera_uvc': True,
        'pure_kernel_sensors': True,
        'archive_sha256': sha(archive),
    }, indent=2) + '\n')
    print(f'Built fuxi pure-kernel board archive on V57AP {BUILD}: '
          f'{len(hid_bindings)} IOHIDDevice + {len(hid_event_bindings)} IOHIDEventService bindings, '
          f'{len(objects)} objects')


if __name__ == '__main__':
    main()
