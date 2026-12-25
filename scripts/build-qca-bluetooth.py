#!/usr/bin/env python3
"""Build QcaBluetooth and SM8550 transport operations for the selected native kernel."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


def find_llvm_objcopy():
    candidates = []
    if os.environ.get('LLVM_PREFIX'):
        candidates.append(Path(os.environ['LLVM_PREFIX']) / 'bin/llvm-objcopy')
    candidates += [
        Path('/opt/homebrew/opt/llvm/bin/llvm-objcopy'),
        Path('/usr/local/opt/llvm/bin/llvm-objcopy'),
    ]
    for path in candidates:
        if path.is_file():
            return str(path)
    if shutil.which('brew'):
        try:
            prefix = subprocess.check_output(['brew', '--prefix', 'llvm'], text=True).strip()
            path = Path(prefix) / 'bin/llvm-objcopy'
            if path.is_file():
                return str(path)
        except subprocess.CalledProcessError:
            pass
    for name in ('llvm-objcopy',):
        found = shutil.which(name)
        if found:
            return found
    raise SystemExit('Cannot locate llvm-objcopy (install Homebrew llvm or set LLVM_PREFIX)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('component', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--tree', type=Path, required=True)
    args = parser.parse_args()

    component = args.component.resolve()
    tree = args.tree.resolve()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)

    subprocess.run([sys.executable, str(component / 'tools/prepare-linux.py')], check=True)
    record = tree / 'build/sheng-source-storage/BootDiagExport.command.json'
    base = json.loads(record.read_text())
    bsd = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/kern_exec.o.json'
    cwd = Path(json.loads('[' + bsd.read_text().strip().rstrip(',') + ']')[0]['directory'])
    soc = tree / 'kits/Sm8550Platform'
    # UART.SK kernel control on iOS/iPadOS; /dev/cu.BLTH serial device on macOS.
    front = 'src/qbt_tty.c' if os.environ.get('UNIXNU_XNU_TARGET') == 'macosx' else 'src/qbt_transport.c'
    sources = [component / f for f in ('src/qbt_core.c', 'src/qbt_linux.c', 'src/qbt_geni.c', front, 'out/linux/btqca.c')]
    sources += [soc / f for f in ('Sm8550GeniUart.c', 'Sm8550Gcc.c', 'Sm8550QupDma.c')]

    llvm_objcopy = find_llvm_objcopy()
    objects = []
    for source in sources:
        obj = out / (source.stem + '.o')
        cc = list(base)
        cc[cc.index('-xc') + 1] = str(source)
        cc[cc.index('-o') + 1] = str(obj)
        if '-MF' in cc:
            cc[cc.index('-MF') + 1] = str(obj.with_suffix('.d'))
        cc += ['-I' + str(d) for d in (
            component / 'include',
            component / 'src',
            component / 'shim',
            component / 'out/linux',
            soc,
            tree / 'kits/ArmSmmu4K',
        )]
        cc += ['-Wno-sign-compare', '-Oz']
        (out / (source.stem + '.command.json')).write_text(json.dumps(cc, indent=2) + '\n')
        result = subprocess.run(cc, cwd=cwd, text=True, capture_output=True)
        (out / (source.stem + '.log')).write_text(result.stdout + result.stderr)
        if result.returncode:
            raise SystemExit(result.stdout + result.stderr)
        if source.stem == 'Sm8550Gcc':
            # LegacyDisplaySupport27 owns the strong apps SMMU lock; Sm8550Gcc provides the
            # single strong sm8550_gcc_update32() shared by USB (QcomDwc3) and Bluetooth.
            subprocess.run([
                llvm_objcopy,
                '--weaken-symbol=_sm8550_apps_smmu_lock',
                '--weaken-symbol=_sm8550_apps_smmu_unlock',
                str(obj),
            ], check=True)
        objects.append(obj)

    (out / 'report.json').write_text(json.dumps({
        'built': True,
        'hardware_verified': False,
        'source': {str(s): hashlib.sha256(s.read_bytes()).hexdigest() for s in sources},
        'objects': {o.name: hashlib.sha256(o.read_bytes()).hexdigest() for o in objects},
    }, indent=2) + '\n')
    for obj in objects:
        print('OBJ ' + str(obj))


if __name__ == '__main__':
    main()
