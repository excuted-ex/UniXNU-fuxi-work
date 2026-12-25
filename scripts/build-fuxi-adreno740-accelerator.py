#!/usr/bin/env python3
"""Build the staged AGXAccelerator class against V57AP iOS 27 (24A446) IOAcceleratorES imports.

Mirrors UniXNU scripts/build-adreno740-accelerator.py while binding to the verified V57AP
IOAcceleratorES metaclass, constructor, and destructor addresses in
scripts/data/ioaccelerator-base-abi-24A446-v57ap.json.
"""
import hashlib
import json
import os
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path.cwd().resolve()
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
OUT = ROOT / 'build/adreno740-accelerator'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))

from kernel_target import ARCH, IOS_VERSION, TRIPLE
from native_prelink import macho as ordinary_macho


def macho(data):
    if len(data) >= 12 and struct.unpack_from('<I', data, 8)[0] & 0xff == 2:
        data = data[:8] + bytes(4) + data[12:]
    return ordinary_macho(data)


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=120, **kw)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or BUILD != '24A446':
    sys.exit(f'fuxi Adreno accelerator builder supports arm64e iOS 27 (24A446), got {ARCH} {IOS_VERSION} {BUILD}')

BASE = 'IOAcceleratorES'
plan_path = DEVICE / 'scripts/data/ioaccelerator-base-abi-24A446-v57ap.json'
plan = json.loads(plan_path.read_text())
if plan['operational_overrides'] or plan['instance_bytes'] != 136 or plan['virtual_entries'] != 168:
    sys.exit('The audited V57AP IOAcceleratorES base is not the expected 136-byte, 168-entry class without operational overrides')

record = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
source = ROOT / 'drivers/Adreno740/NativeAdrenoAccelerator.cpp'
obj = OUT / 'NativeAdrenoAccelerator.o'

# NativeAdrenoAccelerator.cpp includes "../AdrenoMetal/OriginalAcceleratorABI.h".
# When drivers/Adreno740 is overridden by a device submodule, expose UniXNU's
# drivers/AdrenoMetal through an include anchor under OUT so the relative include resolves.
inc_extra = []
for cand in (
    source.resolve().parent.parent / 'AdrenoMetal',
    (ROOT / 'components.toml').resolve().parent / 'drivers/AdrenoMetal',
    ROOT / 'drivers/AdrenoMetal',
):
    if (cand / 'OriginalAcceleratorABI.h').is_file():
        anchor = OUT / 'include-anchor'
        anchor.mkdir(parents=True, exist_ok=True)
        metal_link = OUT / 'AdrenoMetal'
        if metal_link.is_symlink() or metal_link.exists():
            metal_link.unlink()
        metal_link.symlink_to(cand.resolve())
        inc_extra += ['-I', str(anchor)]
        break

cmd, i, args = [], 0, record['arguments']
while i < len(args):
    v = args[i]
    if v == record['file']:
        cmd.append(str(source))
    elif v == '-o':
        cmd += ['-o', str(obj)]
        i += 1
    elif v == '-Xclang' and args[i + 1].startswith('-W'):
        i += 1
    elif not v.startswith('-W') and v not in ('-MD', '-MP'):
        cmd.append(v)
    i += 1
    if v in ('-MF', '-MJ'):
        i += 1
cmd += [
    '-Oz', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
    '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-Wno-overloaded-virtual',
    '-I', str(ROOT / '.cache/xnu-work/osfmk'),
    *inc_extra,
]
subprocess.run(cmd, cwd=record['directory'], check=True)

raw = obj.read_bytes()
im = macho(raw)
st = next(p for c, p, _ in im['commands'] if c == 2)
at, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for k in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, at + k * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))

mangled = f'{len(BASE)}{BASE}'
bindings = {
    f'__ZN{mangled}C2EPK11OSMetaClass': int(plan['protected_compatible_constructor_aliases'][0], 16),
    f'__ZN{mangled}D2Ev': int(plan['nondeleting_destructor'], 16),
    f'__ZN{mangled}10gMetaClassE': int(plan['metaclass'], 16),
}
undefined = {n for n, _, k in symbols if k == 1 and mangled in n}
extra = undefined - set(bindings)
if extra or not undefined & set(bindings):
    sys.exit('Unexpected original-base imports: %s' % sorted(extra))

slide = int(plan['collection_slide'], 16)
text, addresses = '.text\n.p2align 2\n', ''
for n, a in sorted(bindings.items()):
    if n not in undefined:
        continue
    if n.endswith('gMetaClassE'):
        addresses += f'.globl {n}\n.set {n}, {a + slide:#x}\n'
    else:
        addresses += f'.globl {n}.original\n.set {n}.original, {a + slide:#x}\n'
        text += f'.globl {n}\n{n}:\n bti c\n b {n}.original\n'

asm = OUT / 'original-bindings.S'
asm.write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', asm, '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
binding_objects = [OUT / 'original-bindings.o', OUT / 'original-addresses.o']

llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeAdrenoAccelerator.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp', obj, late])


def code(p):
    b = p.read_bytes()
    s = next(s for g in macho(b)['segments'] for s in g['sections'] if s['name'] == '__text')
    return b[s['fileoff']:s['fileoff'] + s['size']]


if code(obj) != code(late):
    sys.exit('Only the owned initializer registration may change')

archive = OUT / 'libAdreno740Accelerator.late.a'
archive.unlink(missing_ok=True)
run(['xcrun', 'ar', 'rcs', archive, late, *binding_objects])

native = ROOT / 'build/adreno740/libAdreno740.a'
if not native.exists():
    sys.exit(f'Expected {native} before staging AGXAccelerator')
run(['xcrun', 'ar', 'rcs', native, late, *binding_objects])

(OUT / 'build-report.json').write_text(json.dumps(dict(
    source_sha256={
        str(source.relative_to(ROOT)): sha(source),
    },
    archive_sha256=sha(archive),
    original_abi_sha256=sha(plan_path),
    bindings={n: hex(a) for n, a in bindings.items()},
    original_instructions_modified=False,
    runtime_qualified=False,
), indent=2) + '\n')
print('PASS: staged V57AP AGXAccelerator built and merged into libAdreno740.a')
