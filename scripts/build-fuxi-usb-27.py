#!/usr/bin/env python3
"""Build libFuxiUsb.a: Xiaomi 13 (fuxi, SM8550) native USB device stack (QcomDwc3 + V57AP AppleUSBXDCI ABI)."""

import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path


def resolve_root():
    env = os.environ.get('UNIXNU_TREE')
    if env:
        return Path(env).resolve()
    here = Path(__file__).resolve()
    for candidate in (Path.cwd(), *here.parents):
        if (candidate / 'build/xnu').is_dir() or (candidate / 'refer/QcomDwc3').is_dir():
            return candidate
    return here.parents[2] / 'UniXNU'


ROOT = resolve_root()
DEVICE = Path(__file__).resolve().parents[1]
OBJ = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
OUT = ROOT / 'build/fuxi-usb'
TRIPLE = 'arm64e-apple-ios27.0'
BUILD = '24A446'
XDCI_ABI_PATH = Path(__file__).resolve().with_name(f'usb-xdci-{BUILD}-v57ap.json')
KERNEL_VA_FLOOR = 0xFFFFFE000AA00000

# All 13 IOService base slots overridden by V57AP AppleUSBXDCI / IOUSBDeviceController
# (verified by PAC SipHash discriminator against usb-xdci-24A446-v57ap.json).
XDCI_BASE_OVERRIDES = [
    (14, 0xEDC5, 'void free() override;'),
    (21, 0x43AA, 'bool init(OSDictionary *dictionary = nullptr) override;'),
    (44, 0x7C85, 'IOReturn setProperties(OSObject *properties) override;'),
    (86, 0x3C68, 'bool start(IOService *provider) override;'),
    (87, 0xB085, 'void stop(IOService *provider) override;'),
    (94, 0x5EC5, 'bool terminate(IOOptionBits options = 0) override;'),
    (111, 0x638E, 'IOWorkLoop *getWorkLoop() const override;'),
    (117, 0x0988, 'IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2, void *param3, void *param4) override;'),
    (155, 0x699E, 'IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;'),
    (156, 0x2B52, 'unsigned long maxCapabilityForDomainState(IOPMPowerFlags domainState) override;'),
    (157, 0xF40E, 'unsigned long initialPowerStateForDomainState(IOPMPowerFlags domainState) override;'),
    (159, 0x0F88, 'IOReturn powerStateWillChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;'),
    (160, 0x8700, 'IOReturn powerStateDidChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;'),
]

# Derived QcomDwc3Xdci override signatures (slot -> (macro, ret, params, mangled_arg_suffix, is_pure)).
XDCI_NAMED_SLOTS = {
    179: ('XDCI_KEEP_CONFIGURATIONS', 'bool', '', 'v', True),
    227: ('XDCI_DESIRED_POWER', 'uint32_t', '', 'v', False),
    267: ('XDCI_TRANSPORT_ACTIVE', 'bool', '', 'v', True),
    268: ('XDCI_POWER_ON', 'IOReturn', '', 'v', True),
    269: ('XDCI_POWER_OFF', 'IOReturn', '', 'v', True),
    270: ('XDCI_PARAMETERS', 'void', '', 'v', True),
    275: ('XDCI_CONTROLLER_RESET', 'IOReturn', '', 'v', False),
    277: ('XDCI_PERIODIC_USAGE', 'uint32_t', '', 'v', True),
    278: ('XDCI_PERIODIC_SET', 'void', 'uint32_t', 'j', True),
}


def require(ok, msg):
    if not ok:
        raise SystemExit(msg)


def run(cmd, **kw):
    if kw.get('text') and 'stdout' not in kw and not kw.get('capture_output'):
        kw['stdout'] = subprocess.PIPE
    return subprocess.run([str(x) for x in cmd], check=True, **kw).stdout


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def llvm_bin():
    for base in (Path('/opt/homebrew/opt/llvm/bin'), Path('/usr/local/opt/llvm/bin')):
        if (base / 'llvm-objcopy').is_file():
            return base
    found = shutil.which('llvm-objcopy')
    require(found, 'llvm-objcopy not found')
    return Path(found).parent


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with Apple's fixed key, mod 0xffff + 1."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xB5, 0xD4, 0xC9, 0xEB, 0x79, 0x10, 0x4A, 0x79, 0x6F, 0xEC, 0x8B, 0x1B, 0x42, 0x87, 0x81, 0xD4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736F6D6570736575 ^ k0, 0x646F72616E646F6D ^ k1, 0x6C7967656E657261 ^ k0, 0x7465646279746573 ^ k1]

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
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xFF; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xFFFF + 1


def macho(data):
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xFEEDFACF and cpu == 0x100000C, 'arm64e Mach-O object')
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
                            found[bits & 0xFFFFFF][0],
                            struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0],
                        )
    return [entries.get(va + 16 + i * 8) for i in range(count)]


def emit_xdci_header(abi, dst):
    """Emit OriginalUsbXdciABI.h with exact V57AP 24A446 AppleUSBXDCI layout and PAC diversities."""
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    base_slots = int(abi['base_slots'])
    inst_size = int(abi['instance_size'], 16)
    pure_target = int(abi['pure_target'], 16)
    slot_idents = abi['slot_idents']

    require(base_slots == 168 and len(slots) == 280 and inst_size == 0x2650,
            f'Unexpected AppleUSBXDCI ABI geometry: base={base_slots}, slots={len(slots)}, size={inst_size:#x}')

    # Verify all 13 IOService override slots match fixture diversities and are non-kernel entries.
    base_override_set = {s for s, _, _ in XDCI_BASE_OVERRIDES}
    for s, want_div, _ in XDCI_BASE_OVERRIDES:
        require(slots[s][1] == want_div, f'XDCI base slot {s}: diversity {slots[s][1]:#x} != {want_div:#x}')
        require(slots[s][0] < KERNEL_VA_FLOOR, f'XDCI base slot {s}: expected kext target, got {slots[s][0]:#x}')
    for s in range(base_slots):
        if s in (0, 1, 7) or s in base_override_set:
            continue
        require(slots[s][0] >= KERNEL_VA_FLOOR,
                f'XDCI base slot {s} ({slots[s][0]:#x}) overrides IOService but is missing from XDCI_BASE_OVERRIDES')

    lines = [
        '// Auto-generated from scripts/usb-xdci-24A446-v57ap.json for V57AP iOS 27.0.1 (24A446).',
        '#pragma once',
        '#include <IOKit/IOService.h>',
        '#include <stdint.h>',
        '',
        '#pragma clang diagnostic push',
        '#pragma clang diagnostic ignored "-Woverloaded-virtual"',
        '',
    ]

    # Macro definitions for QcomDwc3Xdci overrides.
    for slot_idx in sorted(XDCI_NAMED_SLOTS):
        macro, _, _, _, _ = XDCI_NAMED_SLOTS[slot_idx]
        ident = slot_idents[str(slot_idx)]
        lines.append(f'#define {macro} {ident}')

    lines += [
        '',
        'class AppleUSBXDCI : public IOService {',
        '    OSDeclareDefaultStructors(AppleUSBXDCI)',
        f'    unsigned char _apple_usb_xdci_pad[{inst_size:#x} - sizeof(IOService)];',
        'public:',
    ]
    for _, _, decl in XDCI_BASE_OVERRIDES:
        lines.append(f'    {decl}')

    for idx in range(base_slots, len(slots)):
        ident = slot_idents[str(idx)]
        tgt, want_div = slots[idx]
        if idx in XDCI_NAMED_SLOTS:
            _, ret, params, suf, want_pure = XDCI_NAMED_SLOTS[idx]
            require((tgt == pure_target) == want_pure, f'XDCI slot {idx}: pure mismatch')
        else:
            ret, params, suf, want_pure = 'void', '', 'v', False
            require(tgt != pure_target, f'XDCI slot {idx}: unexpected pure virtual slot')
        mangled = f'_ZN12AppleUSBXDCI{len(ident)}{ident}E{suf}'
        got_div = discriminator(mangled)
        require(got_div == want_div, f'XDCI slot {idx} ({mangled}): div {got_div:#x} != {want_div:#x}')
        pure_suffix = ' = 0' if want_pure else ''
        lines.append(f'    virtual {ret} {ident}({params}){pure_suffix};  // slot {idx} (div {want_div:#06x})')

    lines += [
        '};',
        'static_assert(sizeof(IOService) == 0x88, "IOService ABI size changed");',
        f'static_assert(sizeof(AppleUSBXDCI) == {inst_size:#x}, "AppleUSBXDCI ABI size changed");',
        '',
        '#pragma clang diagnostic pop',
        '',
    ]
    dst.write_text('\n'.join(lines))


def replace_once(text, old, new, label):
    require(text.count(old) == 1, f'QcomDwc3 fuxi adaptation failed ({label}): expected 1 occurrence')
    return text.replace(old, new, 1)


def stage_qcom_dwc3(src_dir, dst_dir):
    """Stage QcomDwc3.cpp and QcomEusb2Phy.h with Xiaomi 13 (fuxi) USB 2.0 + Device-only adaptations."""
    dst_dir.mkdir(parents=True, exist_ok=True)

    # 1. Stage QcomEusb2Phy.h with fuxi DTBO (dtbo-fuxi-3.dts:687) PM8550B repeater tuning registers 0x50..0x5b.
    phy_src = (src_dir / 'QcomEusb2Phy.h').read_text()
    phy_src = replace_once(
        phy_src,
        'static const struct {uint8_t offset, value;} kQcomRepeaterTune[] = {{0x51, 0x08}, {0x54, 0x03}, {0x57, 0x05}};',
        '/* Xiaomi 13 (fuxi) dtbo-fuxi-3.dts pm8550b@7 qcom,eusb2-repeater@fd00 device param-override-seq */\n'
        'static const struct {uint8_t offset, value;} kQcomRepeaterTune[] = {\n'
        '    {0x50, 0x00}, {0x51, 0x0a}, {0x52, 0x03}, {0x53, 0x07},\n'
        '    {0x54, 0x01}, {0x55, 0x03}, {0x56, 0x00}, {0x57, 0x07},\n'
        '    {0x58, 0x02}, {0x59, 0x03}, {0x5a, 0x01}, {0x5b, 0x02},\n'
        '};',
        'fuxi repeater tuning table',
    )
    (dst_dir / 'QcomEusb2Phy.h').write_text(phy_src)

    # 1b. Stage QcomUcsi.h verbatim (upstream UniXNU/QcomDwc3 already includes UCSI 1.2/2.0 & timeout recovery).
    shutil.copyfile(src_dir / 'QcomUcsi.h', dst_dir / 'QcomUcsi.h')

    # 2. Stage QcomDwc3.cpp:
    #    - Skip superSpeedInit() & followOrientation() (Xiaomi 13 is USB 2.0 only with no PS5169 retimer).
    #    - Guard QcomDwc3Xhci / Host role under FUXI_USB_DEVICE_ONLY so Device-mode needs only AppleUSBXDCI.
    cpp_src = (src_dir / 'QcomDwc3.cpp').read_text()
    cpp_src = replace_once(
        cpp_src,
        'bool superSpeedInit(bool hostMode = false) {\n'
        '    Region tlmm = {};\n'
        '    if (!mapRegion(tlmm, 0xf100000, 0x10000)) return false;\n'
        '    const bool reverse = tlmm.va[(11 * 0x1000 + 4) / 4] & 1u;                   // orientation-gpios, tlmm 11, active high\n'
        '    native_usb_stats[34] = reverse;\n'
        '    tlmm.map->release();\n'
        '    if (gPhyMuxLock) IOLockLock(gPhyMuxLock);\n'
        '    const bool ok = gDpModeActive ? false : (retimerInit(reverse, hostMode) && qmpInit(reverse));\n'
        '    if (gPhyMuxLock) IOLockUnlock(gPhyMuxLock);\n'
        '    return ok;\n'
        '}',
        'bool superSpeedInit(bool hostMode = false) {\n'
        '    (void)hostMode;\n'
        '    // Xiaomi 13 (fuxi) has no PS5169 retimer / SuperSpeed USB3 lane; stay on eUSB2 High-Speed (480 Mbps)\n'
        '    // without touching TLMM GPIO 7/11/28/29 or i2c@a80000.\n'
        '    return false;\n'
        '}',
        'fuxi disable superSpeedInit',
    )
    cpp_src = replace_once(
        cpp_src,
        'void followOrientation(bool hostMode) {\n'
        '    Region tlmm = {};\n'
        '    if (!mapRegion(tlmm, 0xf100000, 0x10000)) return;\n'
        '    const uint32_t reverse = tlmm.va[(11 * 0x1000 + 4) / 4] & 1u;\n'
        '    tlmm.map->release();\n'
        '    if (gUsbSsDisabled || __atomic_load_n(&gDpModeActive, __ATOMIC_ACQUIRE)) return;\n'
        '    if (gSuperSpeed && reverse != native_usb_stats[34]) {\n'
        '        gSuperSpeed = superSpeedInit(hostMode);\n'
        '        if (!gSuperSpeed) selectUtmiClock();\n'
        '    } else if (gSuperSpeed && gRetimerReady) {\n'
        '        if (gPhyMuxLock) IOLockLock(gPhyMuxLock);\n'
        '        if (!__atomic_load_n(&gDpModeActive, __ATOMIC_ACQUIRE) && (!gRetimerPowered || gRetimerMode == 0u)) {\n'
        '            (void)retimerInit(reverse != 0u, hostMode);\n'
        '        }\n'
        '        if (gPhyMuxLock) IOLockUnlock(gPhyMuxLock);\n'
        '    }\n'
        '}',
        'void followOrientation(bool hostMode) {\n'
        '    (void)hostMode;\n'
        '    // Xiaomi 13 (fuxi) is USB 2.0 only; no orientation GPIO or retimer lane switch.\n'
        '}',
        'fuxi disable followOrientation',
    )
    cpp_src = replace_once(
        cpp_src,
        '// Host mode: Apple\'s xHCI driver as it is on a PCI controller, with what Linux\'s dwc3 host glue requires of the core.\n'
        'class QcomDwc3Xhci : public AppleUSBXHCI {',
        '#if !defined(FUXI_USB_DEVICE_ONLY)\n'
        '// Host mode: Apple\'s xHCI driver as it is on a PCI controller, with what Linux\'s dwc3 host glue requires of the core.\n'
        'class QcomDwc3Xhci : public AppleUSBXHCI {',
        'guard QcomDwc3Xhci start',
    )
    cpp_src = replace_once(
        cpp_src,
        'OSDefineMetaClassAndStructors(QcomDwc3Xhci, AppleUSBXHCI)',
        'OSDefineMetaClassAndStructors(QcomDwc3Xhci, AppleUSBXHCI)\n#endif',
        'guard QcomDwc3Xhci end',
    )
    cpp_src = replace_once(
        cpp_src,
        'QcomDwc3Xhci *gHost;',
        '#if !defined(FUXI_USB_DEVICE_ONLY)\nQcomDwc3Xhci *gHost;\n#endif',
        'guard gHost',
    )
    cpp_src = replace_once(
        cpp_src,
        '            if (gUcsi.partner == kUcsiPartnerDfp) role = kRoleDevice;\n'
        '            else if (gUcsi.partner == kUcsiPartnerUfp || gUcsi.partner == kUcsiPartnerCableUfp) role = kRoleHost;',
        '            if (gUcsi.partner == kUcsiPartnerDfp) role = kRoleDevice;\n'
        '#if !defined(FUXI_USB_DEVICE_ONLY)\n'
        '            else if (gUcsi.partner == kUcsiPartnerUfp || gUcsi.partner == kUcsiPartnerCableUfp) role = kRoleHost;\n'
        '#endif',
        'guard UCSI host role',
    )
    cpp_src = replace_once(
        cpp_src,
        '    wantRole(gForceHost ? kRoleHost : role);',
        '#if defined(FUXI_USB_DEVICE_ONLY)\n'
        '    wantRole(role);\n'
        '#else\n'
        '    wantRole(gForceHost ? kRoleHost : role);\n'
        '#endif',
        'guard forceHost in cableChanged',
    )
    cpp_src = replace_once(
        cpp_src,
        '    } else if (role == kRoleHost && gHostNub) {\n'
        '        // A removed PCI controller\'s path: the family stops its devices and the controller.\n'
        '        __atomic_store_n(&gHostRoleActive, false, __ATOMIC_RELEASE);\n'
        '        gHostNub->terminate(kIOServiceSynchronous);\n'
        '        gHostNub->PMstop();\n'
        '        gHostNub->release();\n'
        '        gHostNub = nullptr; gHost = nullptr;\n'
        '        gHostPortsSeen = 0; gHostHubsSeen = 0; gHostDevsSeen = 0;\n'
        '        QcomDwc3Nub::route(nullptr);\n'
        '    }',
        '#if !defined(FUXI_USB_DEVICE_ONLY)\n'
        '    } else if (role == kRoleHost && gHostNub) {\n'
        '        // A removed PCI controller\'s path: the family stops its devices and the controller.\n'
        '        __atomic_store_n(&gHostRoleActive, false, __ATOMIC_RELEASE);\n'
        '        gHostNub->terminate(kIOServiceSynchronous);\n'
        '        gHostNub->PMstop();\n'
        '        gHostNub->release();\n'
        '        gHostNub = nullptr; gHost = nullptr;\n'
        '        gHostPortsSeen = 0; gHostHubsSeen = 0; gHostDevsSeen = 0;\n'
        '        QcomDwc3Nub::route(nullptr);\n'
        '    }\n'
        '#else\n'
        '    }\n'
        '#endif',
        'guard leaveRole host',
    )
    cpp_src = replace_once(
        cpp_src,
        'static void ensureHostTreePower(QcomDwc3Xhci *host) {',
        '#if !defined(FUXI_USB_DEVICE_ONLY)\nstatic void ensureHostTreePower(QcomDwc3Xhci *host) {',
        'guard ensureHostTreePower + enterHost start',
    )
    cpp_src = replace_once(
        cpp_src,
        '    if (done) gHostNub = nub;\n'
        '    else if (nub) {QcomDwc3Nub::route(nullptr); nub->terminate(kIOServiceSynchronous); nub->PMstop(); nub->release();}\n'
        '}',
        '    if (done) gHostNub = nub;\n'
        '    else if (nub) {QcomDwc3Nub::route(nullptr); nub->terminate(kIOServiceSynchronous); nub->PMstop(); nub->release();}\n'
        '}\n#else\nvoid enterHost() {}\n#endif',
        'guard enterHost end',
    )
    cpp_src = replace_once(
        cpp_src,
        'void hostStats() {',
        '#if !defined(FUXI_USB_DEVICE_ONLY)\nvoid hostStats() {',
        'guard hostStats start',
    )
    cpp_src = replace_once(
        cpp_src,
        '    native_usb_stats[52] = count;\n'
        '    OSSafeReleaseNULL(devices); OSSafeReleaseNULL(match);\n'
        '}',
        '    native_usb_stats[52] = count;\n'
        '    OSSafeReleaseNULL(devices); OSSafeReleaseNULL(match);\n'
        '}\n#else\nvoid hostStats() {}\n#endif',
        'guard hostStats end',
    )
    (dst_dir / 'QcomDwc3.cpp').write_text(cpp_src)
    return dst_dir / 'QcomDwc3.cpp'


def compile_from_record(rec, src, dst, extra=()):
    cmd, args, i = [], rec['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rec['file']:
            cmd.append(str(src))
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
    cmd += [
        '-Oz', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unused-function',
        '-Wno-unused-const-variable', '-Wno-overloaded-virtual', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
        '-mgeneral-regs-only',
        '-I', str(ROOT / '.cache/xnu-work/osfmk'),
        *[str(x) for x in extra],
    ]
    run(cmd, cwd=rec['directory'])


def bind_xdci_abi(obj_path, abi, ios_sdk):
    slide = int(abi['collection_slide'], 16)
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    base_slots = int(abi['base_slots'])
    pure_target = int(abi['pure_target'], 16)
    bindings = {n: int(v, 16) + slide for n, v in abi['bindings'].items()}
    data_syms = {'__ZN12AppleUSBXDCI10gMetaClassE', '__ZTV12AppleUSBXDCI'}

    raw = obj_path.read_bytes()
    found = object_symbols(raw)
    vtables = [n for n, _, k in found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
    require(sorted(vtables) == ['__ZTV11QcomDwc3Nub', '__ZTV12QcomDwc3Xdci'],
            f'Unexpected USB vtables in {obj_path.name}: {vtables}')

    xdci_vt = '__ZTV12QcomDwc3Xdci'
    entries = object_vtable(raw, found, xdci_vt, len(slots) + 1)
    require(all(entries[:len(slots)]) and not entries[len(slots)],
            f'{xdci_vt}: expected exactly {len(slots)} AppleUSBXDCI vtable entries')

    own_prefixes = ('__ZN12QcomDwc3Xdci', '__ZNK12QcomDwc3Xdci')
    base_token = '12AppleUSBXDCI'
    slot_of = {}
    for i, (name, word) in enumerate(entries[:len(slots)]):
        require(
            word >> 63 and (word >> 48) & 1 and ((word >> 49) & 3) == 0 and ((word >> 32) & 0xFFFF) == slots[i][1],
            f'{xdci_vt} slot {i} ({name}) signed with original diversity {slots[i][1]:#x}',
        )
        if name.startswith(own_prefixes):
            continue
        if slots[i][0] < KERNEL_VA_FLOOR:
            require(base_token in name,
                    f'{xdci_vt} slot {i} ({name}) fell back to kernel instead of AppleUSBXDCI ({slots[i][0]:#x})')
            require(slots[i][0] != pure_target,
                    f'{xdci_vt} slot {i} ({name}) is an unimplemented pure virtual slot')
            require(slot_of.setdefault(name, i) == i, f'{name}: maps to one vtable slot')
            require(bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide,
                    f'{xdci_vt} slot {i} ({name}) matches original entry {slots[i][0]:#x}')
        else:
            require(i < base_slots and base_token not in name,
                    f'{xdci_vt} slot {i} ({name}) expected kernel IOService method')

    # Verify all undefined AppleUSBXDCI symbols used by QcomDwc3.o (including direct super:: calls like
    # AppleUSBXDCI::XDCI_DESIRED_POWER and AppleUSBXDCI::XDCI_CONTROLLER_RESET) are bound.
    by_diversity = {}
    for i, (_, d) in enumerate(slots):
        by_diversity.setdefault(d, []).append(i)
    undef_xdci = {n for n, _, k in found if k == 1 and base_token in n}
    for name in sorted(undef_xdci - set(bindings)):
        matches = by_diversity.get(discriminator(name[1:]), [])
        require(len(matches) == 1, f'{name}: expected 1 AppleUSBXDCI slot matching discriminator')
        slot = matches[0]
        require(slots[slot][0] != pure_target, f'{name}: direct call to pure virtual slot {slot}')
        bindings[name] = slots[slot][0] + slide

    asm_text, asm_addresses = '.text\n.p2align 2\n', ''
    for name, va in sorted(bindings.items()):
        if name in data_syms:
            asm_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            asm_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            asm_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'

    (OUT / 'usb-xdci-bindings.S').write_text(asm_text)
    (OUT / 'usb-xdci-addresses.S').write_text(asm_addresses)
    objs = []
    for stem in ('usb-xdci-bindings', 'usb-xdci-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', ios_sdk, '-c',
             OUT / f'{stem}.S', '-o', OUT / f'{stem}.o'])
        objs.append(OUT / f'{stem}.o')
    return bindings, slots, objs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stage-only', type=Path, default=None,
                        help='Only generate headers and stage QcomDwc3 sources into this dir (host self-test)')
    parser.add_argument('--qcom-dwc3', type=Path, default=None,
                        help='Override path to QcomDwc3 checkout (default: <ROOT>/refer/QcomDwc3)')
    args = parser.parse_args()

    abi = json.loads(XDCI_ABI_PATH.read_text())
    if args.qcom_dwc3 is not None:
        dwc3_dir = args.qcom_dwc3.resolve()
    elif (DEVICE / 'drivers/QcomDwc3/QcomDwc3.cpp').is_file():
        dwc3_dir = (DEVICE / 'drivers/QcomDwc3').resolve()
    elif (ROOT / 'drivers/QcomDwc3/QcomDwc3.cpp').is_file():
        dwc3_dir = (ROOT / 'drivers/QcomDwc3').resolve()
    else:
        dwc3_dir = (ROOT / 'refer/QcomDwc3').resolve()
    require((dwc3_dir / 'QcomDwc3.cpp').is_file(), f'missing {dwc3_dir}/QcomDwc3.cpp; initialize drivers/QcomDwc3 submodule')
    require((dwc3_dir / 'QcomEusb2Phy.h').is_file(), f'missing {dwc3_dir}/QcomEusb2Phy.h')
    require((dwc3_dir / 'QcomUcsi.h').is_file(), f'missing {dwc3_dir}/QcomUcsi.h')

    if args.stage_only is not None:
        stage_out = args.stage_only.resolve()
        hdr_dir = stage_out / 'headers'
        hdr_dir.mkdir(parents=True, exist_ok=True)
        emit_xdci_header(abi, hdr_dir / 'OriginalUsbXdciABI.h')
        (hdr_dir / 'OriginalUsbXhciABI.h').write_text('#pragma once\n')
        staged_cpp = stage_qcom_dwc3(dwc3_dir, stage_out / 'staged')
        print(f'PASS stage-only: {hdr_dir / "OriginalUsbXdciABI.h"} + {staged_cpp}')
        return

    OUT.mkdir(parents=True, exist_ok=True)
    hdr_dir = OUT / 'headers'
    hdr_dir.mkdir(parents=True, exist_ok=True)
    emit_xdci_header(abi, hdr_dir / 'OriginalUsbXdciABI.h')
    (hdr_dir / 'OriginalUsbXhciABI.h').write_text('#pragma once\n')
    staged_cpp = stage_qcom_dwc3(dwc3_dir, OUT / 'staged')

    cxx_rec = json.loads((OBJ / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
    ios_sdk = Path(run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip())
    llvm = llvm_bin()
    pkg = DEVICE / 'package'

    inc = [
        '-DFUXI_USB_DEVICE_ONLY=1',
        '-I', hdr_dir,
        '-I', OUT / 'staged',
        '-I', dwc3_dir,
        '-I', pkg,
    ]
    compile_from_record(cxx_rec, staged_cpp, OUT / 'QcomDwc3.o', extra=inc)
    bindings, slots, bind_objs = bind_xdci_abi(OUT / 'QcomDwc3.o', abi, ios_sdk)

    dwc3_late = OUT / 'QcomDwc3.late.o'
    run([llvm / 'llvm-objcopy',
         '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_QcomDwc3.cpp',
         OUT / 'QcomDwc3.o', dwc3_late])

    compile_from_record(cxx_rec, pkg / 'UsbProbe.cpp', OUT / 'UsbProbe.o', extra=['-I', pkg])

    archive = OUT / 'libFuxiUsb.a'
    archive.unlink(missing_ok=True)
    objects = [dwc3_late, *bind_objs, OUT / 'UsbProbe.o']
    run(['xcrun', 'ar', 'rcs', archive, *objects])

    (OUT / 'build-report.json').write_text(json.dumps({
        'kernelcache_sha256': abi['kernelcache_sha256'],
        'vtable': abi['vtable'],
        'slots': len(slots),
        'device_only': True,
        'bindings': {n: hex(v) for n, v in sorted(bindings.items())},
        'archive_sha256': sha(archive),
    }, indent=2) + '\n')
    print(f'Built fuxi V57AP {BUILD} USB archive: {len(bindings)} AppleUSBXDCI bindings, {len(slots)} slots verified')


if __name__ == '__main__':
    main()
