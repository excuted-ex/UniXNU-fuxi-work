#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Download the official Xiaomi 13 (fuxi) HyperOS fastboot archive with resumable HTTP ranges.

Skips downloading automatically when .cache/firmware/fuxi/extracted.json already verifies all
required extracted firmware blobs for the configured [firmware.image] URL.
"""
import argparse
import concurrent.futures
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import threading
import time
import tomllib
import urllib.request

DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
CACHE_DIR = DEVICE / '.cache/firmware/fuxi'
BOARD_PATH = DEVICE / 'board.toml'


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(4 * 1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def _load_pinned_files() -> dict[str, tuple[int | None, str]]:
    extractor = Path(__file__).resolve().with_name('extract-fuxi-firmware.py')
    spec = importlib.util.spec_from_file_location('_fuxi_extract_fw', extractor)
    if spec is None or spec.loader is None:
        return {}
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return dict(getattr(mod, 'PINNED_FILES', {}))


def already_extracted(url: str) -> bool:
    manifest = CACHE_DIR / 'extracted.json'
    if not manifest.is_file():
        return False
    try:
        record = json.loads(manifest.read_text())
    except Exception:
        return False
    if record.get('source_url') != url:
        return False
    files = record.get('files', {})
    pinned = _load_pinned_files()
    if not files or not all(rel in files for rel in pinned):
        return False
    for rel, (exp_bytes, exp_sha) in pinned.items():
        info = files.get(rel) or {}
        if (exp_bytes is not None and info.get('bytes') != exp_bytes) or info.get('sha256') != exp_sha:
            return False
    for rel, info in files.items():
        p = CACHE_DIR / rel
        if not p.is_file() or p.stat().st_size != info.get('bytes') or sha256_file(p) != info.get('sha256'):
            return False
    return True


def main() -> None:
    global DEVICE, CACHE_DIR, BOARD_PATH
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', type=Path, default=None, help='Device repository root')
    parser.add_argument('--connections', type=int, default=32)
    args = parser.parse_args()
    if args.device is not None:
        DEVICE = args.device.expanduser().resolve()
        CACHE_DIR = DEVICE / '.cache/firmware/fuxi'
        BOARD_PATH = DEVICE / 'board.toml'
    if not 1 <= args.connections <= 64:
        parser.error('Use between 1 and 64 connections')

    image = tomllib.load(BOARD_PATH.open('rb'))['firmware']['image']
    url = image['url']
    expected_bytes = int(image['bytes'])
    expected_md5 = image.get('md5')
    expected_sha256 = image.get('sha256')

    if already_extracted(url):
        print(f'fuxi firmware inputs already extracted from {url.rsplit("/", 1)[1]}')
        return

    local_override = os.environ.get('FUXI_ROM_ARCHIVE', '').strip()
    if local_override:
        src = Path(local_override).expanduser().resolve()
        if not src.is_file():
            raise SystemExit(f'FUXI_ROM_ARCHIVE not found: {src}')
        print(f'Using local FUXI_ROM_ARCHIVE: {src}')
        return

    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    target = CACHE_DIR / url.rsplit('/', 1)[1]
    partial = target.with_suffix('.tgz.part')
    state_path = target.with_suffix('.tgz.ranges.json')

    if target.is_file() and target.stat().st_size == expected_bytes and state_path.is_file():
        prev = json.loads(state_path.read_text())
        if prev.get('verified') and prev.get('url') == url and prev.get('bytes') == expected_bytes:
            print(f'Verified archive already present: {target.name}')
            return

    req = urllib.request.Request(url, headers={'Range': 'bytes=0-0'})
    with urllib.request.urlopen(req, timeout=30) as response:
        match = re.fullmatch(r'bytes 0-0/(\d+)', response.headers.get('Content-Range', ''))
        if response.status != 206 or not match or response.read() != b'\x1f':
            raise SystemExit('Expected a ranged gzip response; refusing a whole-body fallback')
        size = int(match[1])
        etag = response.headers.get('ETag')
    if size != expected_bytes:
        raise SystemExit(f'Remote archive size {size} differs from board.toml bytes {expected_bytes}')

    chunk_size = 8 * 1024 * 1024
    count = (size + chunk_size - 1) // chunk_size
    state = {'url': url, 'bytes': size, 'etag': etag, 'chunk_bytes': chunk_size, 'completed': {}}
    if state_path.exists():
        previous = json.loads(state_path.read_text())
        if all(previous.get(k) == state[k] for k in ('url', 'bytes', 'etag', 'chunk_bytes')):
            state = previous
    if target.exists():
        partial = target
    elif state['completed'] and not partial.exists():
        state['completed'] = {}

    fd = os.open(partial, os.O_RDWR | os.O_CREAT, 0o600)
    os.ftruncate(fd, size)
    lock = threading.Lock()
    stop = threading.Event()

    def persist() -> None:
        tmp = state_path.with_suffix('.json.tmp')
        tmp.write_text(json.dumps(state, indent=2) + '\n')
        tmp.replace(state_path)

    def fetch(index: int) -> int:
        begin = index * chunk_size
        end = min(size, begin + chunk_size)
        for attempt in range(8):
            if stop.is_set():
                raise RuntimeError('Download cancelled after another range failed')
            try:
                started = time.monotonic()
                last_progress = started
                headers = {'Range': f'bytes={begin}-{end - 1}'}
                if etag:
                    headers['If-Match'] = etag
                request = urllib.request.Request(url, headers=headers)
                digest = hashlib.sha256()
                pos = begin
                with urllib.request.urlopen(request, timeout=45) as resp:
                    if resp.status != 206 or resp.headers.get('Content-Range') != f'bytes {begin}-{end - 1}/{size}':
                        raise RuntimeError('Range response does not match requested extent')
                    while pos < end:
                        now = time.monotonic()
                        if now - last_progress > 45:
                            raise TimeoutError('Range stalled for over 45 seconds')
                        if now - started > 300:
                            raise TimeoutError('Slow range exceeded 300-second budget')
                        blob = resp.read1(min(256 * 1024, end - pos))
                        if not blob:
                            raise RuntimeError('Truncated range response')
                        last_progress = time.monotonic()
                        digest.update(blob)
                        written = 0
                        while written < len(blob):
                            written += os.pwrite(fd, blob[written:], pos + written)
                        pos += len(blob)
                with lock:
                    state['completed'][str(index)] = digest.hexdigest()
                    if len(state['completed']) % 4 == 0 or len(state['completed']) >= count - 32:
                        persist()
                return end - begin
            except Exception:
                if attempt == 7:
                    stop.set()
                    raise
                time.sleep(min(5.0, 0.75 * (attempt + 1)))
        return 0

    try:
        pending = []
        for idx in range(count):
            prev_hash = state['completed'].get(str(idx))
            if prev_hash:
                blob = os.pread(fd, min(chunk_size, size - idx * chunk_size), idx * chunk_size)
                if hashlib.sha256(blob).hexdigest() == prev_hash:
                    continue
                del state['completed'][str(idx)]
            pending.append(idx)
        persist()
        started = time.monotonic()
        last = started
        received = 0
        print(f'{size / 1024**3:.2f} GiB; {args.connections} connections; {len(pending)}/{count} ranges pending', flush=True)
        if partial != target and pending:
            with concurrent.futures.ThreadPoolExecutor(max_workers=args.connections) as ex:
                futures = [ex.submit(fetch, idx) for idx in pending]
                for fut in concurrent.futures.as_completed(futures):
                    received += fut.result()
                    now = time.monotonic()
                    if now - last >= 10:
                        rate = received / 1024**2 / max(0.1, now - started)
                        print(f'{len(state["completed"])}/{count} ranges; {rate:.1f} MiB/s', flush=True)
                        last = now
    finally:
        with lock:
            persist()
        os.close(fd)

    md5 = hashlib.md5()
    sha256 = hashlib.sha256()
    with partial.open('rb') as archive:
        while blob := archive.read(4 * 1024 * 1024):
            md5.update(blob)
            sha256.update(blob)
    if expected_md5 and md5.hexdigest() != expected_md5:
        raise SystemExit(f'Archive MD5 mismatch: {md5.hexdigest()} != {expected_md5}')
    if expected_sha256 and sha256.hexdigest() != expected_sha256:
        raise SystemExit(f'Archive SHA-256 mismatch: {sha256.hexdigest()} != {expected_sha256}')
    state.update(md5=md5.hexdigest(), sha256=sha256.hexdigest(), verified=True)
    persist()
    if partial != target:
        partial.replace(target)
    print(f'Verified archive: {target.name}; SHA-256 {sha256.hexdigest()}', flush=True)


if __name__ == '__main__':
    main()
