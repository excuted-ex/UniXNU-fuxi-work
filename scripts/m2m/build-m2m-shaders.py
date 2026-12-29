#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Regenerate package/M2mShaders.h, the M2M scaler's A740 compute shaders and packets.

The shader source is M2mShader.h (NIR). It is compiled with the pinned Mesa that NativeMetal compiles with, and the packets that prepare
the CP and bind the shader come from NativeMetal's PM4 encoder. The output is committed; the kernel build does not run this. The default filter, package/M2mFilter.h, comes from MeasureM2mFilter.m.

  scripts/m2m/build-m2m-shaders.py --mesa-src <src> --mesa-build <build>
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parents[1]
LIBS = ['freedreno/ir3/libfreedreno_ir3.a', 'freedreno/isa/libir3encode.a', 'freedreno/isa/libir3decode.a', 'freedreno/common/libfreedreno_common.a',
        'compiler/nir/libnir.a', 'compiler/libcompiler.a', 'compiler/isaspec/libisaspec.a', 'util/libmesa_util.a', 'util/libmesa_util_simd.a',
        'util/blake3/libblake3.a', 'c11/impl/libmesa_util_c11.a']


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--mesa-src', type=Path, required=True)
    parser.add_argument('--mesa-build', type=Path, required=True)
    parser.add_argument('--native-metal', type=Path, default=DEVICE / 'drivers/NativeMetal')
    a = parser.parse_args()
    pm4 = a.native_metal / 'cpp/pm4-a740'
    mesa = ['-DHAVE_FUNC_ATTRIBUTE_PACKED=1', '-DUTIL_ARCH_LITTLE_ENDIAN=1', '-DUTIL_ARCH_BIG_ENDIAN=0', '-DHAVE_PTHREAD=1',
            '-DHAVE_TIMESPEC_GET=1', '-DHAVE_STRUCT_TIMESPEC=1', '-DNDEBUG', '-I', DEVICE / 'package']
    for root, subs in ((a.mesa_src, ('include', 'src', 'src/compiler', 'src/compiler/nir', 'src/freedreno', 'src/freedreno/common', 'src/freedreno/ir3')),
                       (a.mesa_build, ('src', 'src/compiler', 'src/compiler/nir', 'src/freedreno/ir3', 'src/freedreno/isa', 'src/freedreno/common'))):
        for sub in subs:
            mesa += ['-isystem', root / sub]
    encoder = ['-I', a.native_metal / 'schema/include', '-I', pm4 / 'include', '-I', pm4 / 'third_party/mesa-registers/generated']
    with tempfile.TemporaryDirectory(prefix='m2m-') as td:
        work = Path(td)
        objects = []
        for source, flags in ((HERE / 'GenM2mShaders.cpp', mesa), (HERE / 'GenM2mPm4.cpp', encoder), (pm4 / 'src/ib_writer.cpp', encoder)):
            objects.append(work / (source.stem + '.o'))
            subprocess.run(['clang++', '-std=c++20', '-O1', '-w', *flags, '-c', source, '-o', objects[-1]], check=True)
        tool = work / 'gen'
        search = [f'-L{d}' for d in ('/opt/homebrew/lib', '/usr/local/lib') if Path(d).is_dir()]
        subprocess.run(['clang++', *objects, *[a.mesa_build / 'src' / lib for lib in LIBS], *search, '-lz', '-lzstd', '-o', tool], check=True)
        subprocess.run([tool, DEVICE / 'package/M2mShaders.h'], check=True)


if __name__ == '__main__':
    main()
