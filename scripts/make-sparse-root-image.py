#!/usr/bin/env python3
"""Convert a raw root image to an Android sparse image, streaming both ways.

Long runs of zero (or same 4-byte fill) blocks become FILL chunks; everything
else is packed into at most --chunk-bytes RAW chunks. Short zero runs stay
inside RAW chunks so an APFS image with scattered single zero blocks does not
turn into millions of tiny chunks (which make fastboot very slow).
"""
import argparse
import struct
from pathlib import Path

BLOCK = 4096
RAW, FILL = 0xCAC1, 0xCAC2
HEADER = 28
CHUNK_HEADER = 12
MIB = 1 << 20


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('raw', type=Path, help='the raw root image')
    parser.add_argument('sparse', type=Path, help='the sparse image to write')
    parser.add_argument('--block', type=int, default=BLOCK)
    parser.add_argument('--chunk-bytes', type=int, default=8 * MIB, help='largest RAW chunk (multiple of the block)')
    parser.add_argument('--min-fill-bytes', type=int, default=128 * 1024,
                        help='shortest zero run emitted as a FILL chunk (multiple of the block, <= chunk-bytes)')
    args = parser.parse_args()

    size = args.raw.stat().st_size
    if size % args.block:
        raise SystemExit(f'{args.raw}: {size} bytes is not a multiple of the {args.block}-byte block')
    if args.chunk_bytes % args.block or args.chunk_bytes % 4:
        raise SystemExit('--chunk-bytes must be a multiple of the block size')
    if args.min_fill_bytes % args.block or args.min_fill_bytes <= 0 or args.min_fill_bytes > args.chunk_bytes:
        raise SystemExit('--min-fill-bytes must be a positive multiple of the block size and <= --chunk-bytes')
    total_blocks = size // args.block
    chunk_blocks = args.chunk_bytes // args.block
    min_fill_blocks = args.min_fill_bytes // args.block

    chunks = 0
    raw = bytearray()
    zero_run = 0
    zero = bytes(args.block)
    zero4 = bytes(4)
    with args.raw.open('rb') as source, args.sparse.open('wb') as target:
        target.write(struct.pack('<IHHHHIIII', 0xED26FF3A, 1, 0, HEADER, CHUNK_HEADER,
                                 args.block, total_blocks, 0, 0))

        def flush_raw():
            nonlocal chunks
            if not raw:
                return
            data = bytes(raw)
            raw.clear()
            target.write(struct.pack('<HHII', RAW, 0, len(data) // args.block, CHUNK_HEADER + len(data)))
            target.write(data)
            chunks += 1

        def flush_fill(count, fill):
            nonlocal chunks
            target.write(struct.pack('<HHII', FILL, 0, count, CHUNK_HEADER + 4))
            target.write(fill)
            chunks += 1

        def flush_zero_run():
            nonlocal zero_run
            if not zero_run:
                return
            if zero_run >= min_fill_blocks:
                flush_raw()
                flush_fill(zero_run, zero4)
            else:
                # Short zero run: keep it inline in the RAW stream. Zero bytes
                # are already in the file; extending with zero slices is cheap.
                need = zero_run * args.block
                if len(raw) + need > args.chunk_bytes:
                    flush_raw()
                raw.extend(bytes(need))
                if len(raw) >= args.chunk_bytes:
                    flush_raw()
            zero_run = 0

        remaining = total_blocks
        while remaining:
            batch = source.read(min(chunk_blocks, remaining) * args.block)
            if len(batch) % args.block:
                raise SystemExit(f'{args.raw}: short read')
            remaining -= len(batch) // args.block
            view = memoryview(batch)
            for at in range(0, len(view), args.block):
                block = view[at:at + args.block]
                if block == zero:
                    zero_run += 1
                    continue
                if zero_run:
                    flush_zero_run()
                if len(raw) + args.block > args.chunk_bytes:
                    flush_raw()
                raw += block
                if len(raw) >= args.chunk_bytes:
                    flush_raw()
        flush_zero_run()
        flush_raw()
        target.seek(0)
        target.write(struct.pack('<IHHHHIIII', 0xED26FF3A, 1, 0, HEADER, CHUNK_HEADER,
                                 args.block, total_blocks, chunks, 0))

    written = args.sparse.stat().st_size
    print(f'sparse: {total_blocks} blocks, {chunks} chunks, {written} bytes '
          f'({100 * written / size:.0f}% of the {size}-byte raw image)')


if __name__ == '__main__':
    main()
