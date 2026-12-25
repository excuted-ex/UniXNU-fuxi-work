#!/usr/bin/env python3
"""Repack a fuxi Android v4 boot image with InPlace.S and no appended DTB."""
import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

FD_BASE = 0xA8001000
FD_SIZE = 0x300000
SHIM_SIZE = 4096
EXTRA_BIN = '/opt/homebrew/opt/llvm/bin:/opt/homebrew/opt/lld/bin:/usr/local/opt/llvm/bin:/usr/local/opt/lld/bin'


def find_tool(name: str) -> str:
    search = EXTRA_BIN + os.pathsep + os.environ.get('PATH', '')
    path = shutil.which(name, path=search)
    if not path:
        raise SystemExit(f'missing LLVM tool: {name}')
    return path


def fnv1a_32(data: bytes) -> int:
    value = 0x811C9DC5
    for byte in data:
        value = ((value ^ byte) * 0x01000193) & 0xFFFFFFFF
    return value


def compile_inplace_shim(source: Path, fd_base: int, fd_size: int, image_bytes: int, checksum: int) -> bytes:
    clang = find_tool('clang')
    lld = find_tool('ld.lld')
    objcopy = find_tool('llvm-objcopy')
    with tempfile.TemporaryDirectory(prefix='fuxi-inplace-') as td:
        work = Path(td)
        obj, elf, binary = work / 'shim.o', work / 'shim.elf', work / 'shim.bin'
        subprocess.run([
            clang, '--target=aarch64-none-elf', '-c',
            f'-DFD_BASE={fd_base}', f'-DFD_SIZE={fd_size}',
            f'-DIMAGE_BYTES={image_bytes}', f'-DFD_CHECKSUM={checksum}',
            str(source), '-o', str(obj),
        ], check=True)
        subprocess.run([
            lld, '--image-base=0', '-Ttext=0', '--entry=_Head', '--build-id=none',
            str(obj), '-o', str(elf),
        ], check=True)
        subprocess.run([objcopy, '-j', '.text', '-O', 'binary', str(elf), str(binary)], check=True)
        shim = binary.read_bytes()
    if len(shim) != SHIM_SIZE or shim[56:60] != b'ARM\x64':
        raise SystemExit('invalid InPlace.S shim size or magic')
    if struct.unpack_from('<3Q', shim, 8) != (0, image_bytes, 0xA):
        raise SystemExit('invalid InPlace.S ARM64 Image header')
    return shim


def repack(image: Path, shim_source: Path, output: Path, fd_base: int, fd_size: int) -> None:
    src = image.read_bytes()
    if src[:8] != b'ANDROID!':
        raise SystemExit(f'{image}: missing ANDROID! magic')
    hdr_ver = struct.unpack_from('<I', src, 40)[0]
    if hdr_ver != 4:
        raise SystemExit(f'{image}: expected header_version 4, got {hdr_ver}')
    ksize = struct.unpack_from('<I', src, 8)[0]
    rsize = struct.unpack_from('<I', src, 12)[0]
    sig_sz = struct.unpack_from('<I', src, 1580)[0]
    if rsize != 0:
        raise SystemExit(f'{image}: expected embedded payload (ramdisk_size == 0), got {rsize}')

    koff = 4096
    kernel_orig = src[koff:koff + ksize]
    if len(kernel_orig) < SHIM_SIZE + fd_size:
        raise SystemExit(f'{image}: kernel shorter than shim + FD')
    fd_and_rest = kernel_orig[SHIM_SIZE:]
    fd = fd_and_rest[:fd_size]
    if fd[0x28:0x2C] != b'_FVH':
        raise SystemExit(f'{image}: missing _FVH signature in FD')
    rest = fd_and_rest[fd_size:]
    if rest[:8] == b'UNXNFAT1':
        chunk_count = struct.unpack_from('<I', rest, 20)[0]
        last_off, last_len = struct.unpack_from('<II', rest, 24 + (chunk_count - 1) * 8)
        payload_len = (last_off + last_len + 4095) & ~4095
        payload = rest[:payload_len]
    else:
        payload = b''

    fd_and_payload = fd + payload
    pad = (-len(fd_and_payload)) & 0xFFF
    if pad:
        fd_and_payload += b'\x00' * pad
    image_bytes = SHIM_SIZE + len(fd_and_payload)
    checksum = fnv1a_32(fd)
    shim = compile_inplace_shim(shim_source, fd_base, fd_size, image_bytes, checksum)
    kernel_new = shim + fd_and_payload

    hdr = bytearray(src[:4096])
    struct.pack_into('<I', hdr, 8, len(kernel_new))
    struct.pack_into('<I', hdr, 12, 0)
    struct.pack_into('<I', hdr, 1580, sig_sz)
    kpad = (-len(kernel_new)) & 0xFFF
    out_bytes = bytes(hdr) + kernel_new + (b'\x00' * kpad) + (b'\x00' * sig_sz)

    tmp = output.with_suffix(output.suffix + '.tmp')
    tmp.write_bytes(out_bytes)
    tmp.replace(output)
    print(f'Repacked {output}: {len(out_bytes)} B (text_off=0, flags=0xa, fd_checksum={checksum:#010x}, payload={len(payload)} B, sig_sz={sig_sz})')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('--shim', type=Path, required=True)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--fd-base', type=lambda s: int(s, 0), default=FD_BASE)
    parser.add_argument('--fd-size', type=lambda s: int(s, 0), default=FD_SIZE)
    args = parser.parse_args()
    repack(args.image, args.shim, args.output or args.image, args.fd_base, args.fd_size)


if __name__ == '__main__':
    main()
