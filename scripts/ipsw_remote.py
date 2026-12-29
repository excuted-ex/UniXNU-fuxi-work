#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read single files from the OS volume of an IPSW on Apple's CDN with HTTP range requests.

IPSW (ZIP, stored) -> Apple Encrypted Archive -> APFS. Only the blocks a file needs are downloaded, about 10 MB for the
CMCapture files of one device. Uses curl, openssl and libcompression of macOS.

References: AEA layout and key derivation https://theapplewiki.com/wiki/Apple_Encrypted_Archive, HPKE RFC 9180,
APFS "Apple File System Reference"."""
import base64
import ctypes
import functools
import hashlib
import hmac
import json
import plistlib
import struct
import subprocess
import zlib

CURL = ['curl', '-sSL', '--fail', '--retry', '5', '--retry-all-errors', '-m', '300']
PAGE = 4096

# ---- crypto ----
P = 0xffffffff00000001000000000000000000000000ffffffffffffffffffffffff
GX = 0x6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296
GY = 0x4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5


def _ec_add(a, b):
    if a is None:
        return b
    if b is None:
        return a
    if a[0] == b[0]:
        if (a[1] + b[1]) % P == 0:
            return None
        s = (3 * a[0] * a[0] - 3) * pow(2 * a[1], -1, P)
    else:
        s = (b[1] - a[1]) * pow(b[0] - a[0], -1, P)
    x = (s * s - a[0] - b[0]) % P
    return x, (s * (a[0] - x) - a[1]) % P


def _ec_mul(k, pt):
    r = None
    while k:
        if k & 1:
            r = _ec_add(r, pt)
        pt = _ec_add(pt, pt)
        k >>= 1
    return r


def _mac(key, data):
    return hmac.new(key, data, hashlib.sha256).digest()


def _expand(prk, info, n):
    t, out, i = b'', b'', 1
    while len(out) < n:
        t = _mac(prk, t + info + bytes([i]))
        out += t
        i += 1
    return out[:n]


def _hkdf(ikm, info, n, salt=b''):
    return _expand(_mac(salt or bytes(32), ikm), info, n)


def _ctr(key, iv, data):
    return subprocess.run(['openssl', 'enc', '-d', '-aes-256-ctr', '-nopad', '-K', key.hex(), '-iv', iv.hex()],
                          input=data, check=True, capture_output=True).stdout


def _hpke_open(pem, enc, sealed):
    """Base mode, DHKEM(P-256, HKDF-SHA256), HKDF-SHA256, AES-256-GCM. The caller checks the key with the archive MAC."""
    der = base64.b64decode(b''.join(line for line in pem.splitlines() if not line.startswith(b'-----')))
    i = der.index(b'\x02\x01\x01\x04\x20') + 5  # ECPrivateKey: version 1, 32-byte key
    d = int.from_bytes(der[i:i + 32], 'big')
    point = lambda q: b'\x04' + q[0].to_bytes(32, 'big') + q[1].to_bytes(32, 'big')
    peer = (int.from_bytes(enc[1:33], 'big'), int.from_bytes(enc[33:65], 'big'))
    dh = _ec_mul(d, peer)[0].to_bytes(32, 'big')

    def extract(suite, salt, label, ikm):
        return _mac(salt or bytes(32), b'HPKE-v1' + suite + label + ikm)

    def expand(suite, prk, label, info, n):
        return _expand(prk, struct.pack('>H', n) + b'HPKE-v1' + suite + label + info, n)

    kem = b'KEM' + struct.pack('>H', 0x10)
    suite = b'HPKE' + struct.pack('>HHH', 0x10, 1, 2)
    shared = expand(kem, extract(kem, b'', b'eae_prk', dh), b'shared_secret', enc + point(_ec_mul(d, (GX, GY))), 32)
    ctx = b'\0' + extract(suite, b'', b'psk_id_hash', b'') + extract(suite, b'', b'info_hash', b'')
    secret = extract(suite, shared, b'secret', b'')
    key = expand(suite, secret, b'key', ctx, 32)
    nonce = expand(suite, secret, b'base_nonce', ctx, 12)
    return _ctr(key, nonce + b'\0\0\0\2', sealed[:-16])


# ---- compression ----
_LIB = None
_ALG = {'e': 0x801, '4': 0x100, 'x': 0x306, 'z': 0x205, 'b': 0x702, 'lzvn': 0x900}


def _decode(alg, src, n):
    global _LIB
    if _LIB is None:
        _LIB = ctypes.CDLL('/usr/lib/libcompression.dylib')
        _LIB.compression_decode_buffer.restype = ctypes.c_size_t
        _LIB.compression_decode_buffer.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t,
                                                   ctypes.c_void_p, ctypes.c_int]
    buf = ctypes.create_string_buffer(n)
    got = _LIB.compression_decode_buffer(buf, n, src, len(src), None, _ALG[alg])
    if got != n:
        raise ValueError(f'decompressed {got} of {n} bytes')
    return buf.raw


# ---- HTTP and ZIP ----
def _range(url, off, n):
    out = subprocess.run(CURL + ['-r', f'{off}-{off + n - 1}', url], check=True, capture_output=True).stdout
    if len(out) != n:
        raise IOError(f'{url}: {len(out)} of {n} bytes at {off}')
    return out


def _zip_members(url):
    head = subprocess.run(CURL + ['-I', url], check=True, capture_output=True, text=True).stdout
    size = int([line.split(':')[1] for line in head.splitlines() if line.lower().startswith('content-length:')][-1])
    tail = _range(url, size - 0x10000, 0x10000)
    cd_size, cd_off = struct.unpack_from('<II', tail, tail.rindex(b'PK\5\6') + 12)
    loc = tail.rfind(b'PK\6\7')
    if loc >= 0:
        cd_size, cd_off = struct.unpack_from('<QQ', _range(url, struct.unpack_from('<Q', tail, loc + 8)[0], 56), 40)
    cd, p, members = _range(url, cd_off, cd_size), 0, {}
    while cd[p:p + 4] == b'PK\1\2':
        method = struct.unpack_from('<H', cd, p + 10)[0]
        csize, usize = struct.unpack_from('<II', cd, p + 20)
        nl, xl, cl = struct.unpack_from('<HHH', cd, p + 28)
        off = struct.unpack_from('<I', cd, p + 42)[0]
        name, x, q = cd[p + 46:p + 46 + nl].decode(), cd[p + 46 + nl:p + 46 + nl + xl], 0
        while q + 4 <= len(x):
            tag, n = struct.unpack_from('<HH', x, q)
            if tag == 1:
                wide = list(struct.unpack(f'<{n // 8}Q', x[q + 4:q + 4 + n // 8 * 8]))
                usize = wide.pop(0) if usize == 0xffffffff else usize
                csize = wide.pop(0) if csize == 0xffffffff else csize
                off = wide.pop(0) if off == 0xffffffff else off
            q += 4 + n
        members[name] = (method, csize, off)
        p += 46 + nl + xl + cl
    return members


def _member(url, entry):
    a, b = struct.unpack_from('<HH', _range(url, entry[2], 30), 26)
    return entry[2] + 30 + a + b


class Archive:
    """Decrypted view of an AEA (profile 1, symmetric key) inside the IPSW."""

    def __init__(self, url, base, size):
        self.url, self.base, self.size = url, base, size
        h = self._raw(0, 0x8000)
        if h[:4] != b'AEA1':
            raise ValueError('not an Apple Encrypted Archive')
        end, p, fields = 12 + struct.unpack_from('<I', h, 8)[0], 12, {}
        while p < end:
            n = struct.unpack_from('<I', h, p)[0]
            k, _, v = h[p + 4:p + n].partition(b'\0')
            fields[k.decode()] = v
            p += n
        r = json.loads(fields['com.apple.wkms.fcs-response'])
        pem = subprocess.run(CURL + [fields['com.apple.wkms.fcs-key-url'].decode()], check=True, capture_output=True).stdout
        key = _hpke_open(pem, base64.b64decode(r['enc-request']), base64.b64decode(r['wrapped-key']))
        self.main = _hkdf(key, b'AEA_AMK' + h[4:8], 32, h[end:end + 32])
        k, root = _hkdf(self.main, b'AEA_RHEK', 80), h[end + 64:end + 112]
        cluster_mac = h[end + 112:end + 144]
        extra = cluster_mac + h[12:end]
        if _mac(k[:32], extra + root + struct.pack('<Q', len(extra))) != h[end + 32:end + 64]:
            raise ValueError('archive key does not match')
        root = _ctr(k[32:64], k[64:80], root)
        _, _, self.segment, self.per_cluster, comp, check = struct.unpack_from('<QQIIBB', root)
        self.comp, self.check = chr(comp), {0: 0, 1: 8, 2: 32}[check]
        self.next, self.clusters = end + 144, []

    def _raw(self, off, n):
        return _range(self.url, self.base + off, min(n, self.size - off))

    def _segments(self, i):
        while len(self.clusters) <= i:
            ck = _hkdf(self.main, b'AEA_CK' + struct.pack('<I', len(self.clusters)), 32)
            k, step = _hkdf(ck, b'AEA_CHEK', 80), 8 + self.check
            head = _ctr(k[32:64], k[64:80], self._raw(self.next, self.per_cluster * step))
            off, segs = self.next + self.per_cluster * (step + 32) + 32, []
            for q in range(self.per_cluster):
                plain, packed = struct.unpack_from('<II', head, q * step)
                segs.append((off, plain, packed))
                off += packed
            self.clusters.append((ck, segs))
            self.next = off
        return self.clusters[i]

    @functools.lru_cache(64)
    def _load(self, n):
        ck, segs = self._segments(n // self.per_cluster)
        off, plain, packed = segs[n % self.per_cluster]
        k = _hkdf(ck, b'AEA_SK' + struct.pack('<I', n % self.per_cluster), 80)
        d = _ctr(k[32:64], k[64:80], self._raw(off, packed))
        return d if plain == packed else _decode(self.comp, d, plain)

    def read(self, off, n):
        out = b''
        while len(out) < n:
            i, x = divmod(off + len(out), self.segment)
            out += self._load(i)[x:x + n - len(out)]
        return out


class Volume:
    """The first volume of an APFS container, read only."""

    def __init__(self, archive):
        self.a = archive
        sb = self.block(0)
        base, best = struct.unpack_from('<Q', sb, 0x70)[0], 0
        for i in range(struct.unpack_from('<I', sb, 0x68)[0] & 0x7fffffff):  # newest superblock of the checkpoints
            b = self.block(base + i)
            if b[32:36] == b'NXSB' and struct.unpack_from('<Q', b, 16)[0] > best:
                best, sb = struct.unpack_from('<Q', b, 16)[0], b
        v = self.block(self._omap(struct.unpack_from('<Q', sb, 0xa0)[0], struct.unpack_from('<Q', sb, 0xb8)[0]))
        self.flags = struct.unpack_from('<Q', v, 0x38)[0]
        self.omap, self.root = struct.unpack_from('<QQ', v, 0x80)
        if v[32:36] != b'APSB' or self.flags & 0x20:
            raise ValueError('unsupported APFS volume')

    @functools.lru_cache(4096)
    def block(self, n):
        return self.a.read(n * PAGE, PAGE)

    @staticmethod
    def _records(b):
        flags, level, count = struct.unpack_from('<HHI', b, 32)
        toc = 56 + struct.unpack_from('<H', b, 40)[0]
        keys, end, out = toc + struct.unpack_from('<H', b, 42)[0], PAGE - (40 if flags & 1 else 0), []
        for i in range(count):
            if flags & 4:
                k, v = struct.unpack_from('<HH', b, toc + 4 * i)
                out.append((b[keys + k:keys + k + 16], b[end - v:end - v + 16]))
            else:
                k, kl, v, vl = struct.unpack_from('<HHHH', b, toc + 8 * i)
                out.append((b[keys + k:keys + k + kl], b[end - v:end - v + vl]))
        return level, out

    def _omap(self, omap, oid):
        n = struct.unpack_from('<Q', self.block(omap), 0x30)[0]
        while True:
            level, recs = self._records(self.block(n))
            k, v = [r for i, r in enumerate(recs) if i == 0 or struct.unpack_from('<Q', r[0])[0] <= oid][-1]
            if level == 0:
                if struct.unpack_from('<Q', k)[0] != oid:
                    raise KeyError(oid)
                return struct.unpack_from('<Q', v, 8)[0]
            n = struct.unpack_from('<Q', v)[0]

    def _scan(self, node, low):
        level, recs = self._records(self.block(self._omap(self.omap, node)))
        key = lambda k: (struct.unpack_from('<Q', k)[0] & (1 << 60) - 1, struct.unpack_from('<Q', k)[0] >> 60)
        start = max([i for i, r in enumerate(recs) if key(r[0]) < low], default=0)
        for k, v in recs[start:]:
            if level:
                yield from self._scan(struct.unpack_from('<Q', v)[0], low)
            elif key(k) >= low:
                yield key(k), k, v

    def records(self, oid, kind=0):
        for (o, t), k, v in self._scan(self.root, (oid, kind)):
            if o != oid or (kind and t != kind):
                return
            yield t, k, v

    def lookup(self, path):
        ino = 2
        for part in path.strip('/').split('/'):
            for _, k, v in self.records(ino, 9):
                if k[12 if self.flags & 9 else 10:].split(b'\0')[0].decode() == part:
                    ino = struct.unpack_from('<Q', v)[0]
                    break
            else:
                raise FileNotFoundError(path)
        return ino

    def _stream(self, oid, size):
        out = b''
        for _, _, v in self.records(oid, 8):
            n, block = struct.unpack_from('<QQ', v)
            out += self.a.read(block * PAGE, n & (1 << 56) - 1)
        return out[:size]

    def read(self, path):
        ino, size, data, attrs = self.lookup(path), 0, 0, {}
        for t, k, v in self.records(ino):
            if t == 3:
                data = struct.unpack_from('<Q', v, 8)[0]
                if len(v) > 92:
                    n, q = struct.unpack_from('<H', v, 92)[0], 0
                    for i in range(n):
                        kind, _, sz = struct.unpack_from('<BBH', v, 96 + 4 * i)
                        if kind == 8:
                            size = struct.unpack_from('<Q', v, 96 + 4 * n + q)[0]
                        q += sz + 7 & ~7
            elif t == 4:
                flags, n = struct.unpack_from('<HH', v)
                value = v[4:4 + n] if flags & 2 else self._stream(*struct.unpack_from('<QQ', v, 4))
                attrs[k[10:].split(b'\0')[0].decode()] = value
        if 'com.apple.decmpfs' not in attrs:
            return self._stream(data, size)
        head = attrs['com.apple.decmpfs']
        kind, size = struct.unpack_from('<IQ', head, 4)
        body, alg = head[16:], 'lzvn' if kind in (7, 8) else 'e'

        def chunk(c, n):
            return c[1:1 + n] if len(c) == n + 1 else _decode(alg, c, n)
        if kind in (1, 9):
            return body[-size:]
        if kind == 3:
            return body[1:] if body[0] == 0xff else zlib.decompress(body)
        if kind in (7, 11):
            return chunk(body, size)
        if kind not in (4, 8, 12):
            raise ValueError(f'{path}: compression type {kind}')
        fork = attrs['com.apple.ResourceFork']
        if kind == 4:
            start = struct.unpack_from('>I', fork)[0] + 4
            table = [struct.unpack_from('<II', fork, start + 4 + 8 * i)
                     for i in range(struct.unpack_from('<I', fork, start)[0])]
            blocks = [fork[start + off:start + off + n] for off, n in table]
            return b''.join(b[1:] if b[0] == 0xff else zlib.decompress(b) for b in blocks)
        offs = struct.unpack_from(f"<{struct.unpack_from('<I', fork)[0] // 4}I", fork)
        return b''.join(chunk(fork[a:b], min(0x10000, size - 0x10000 * i)) for i, (a, b) in enumerate(zip(offs, offs[1:])))


def os_volume(url):
    members = _zip_members(url)
    m = members['BuildManifest.plist']
    raw = _range(url, _member(url, m), m[1])
    manifest = plistlib.loads(raw if m[0] == 0 else zlib.decompress(raw, -15))
    image = members[manifest['BuildIdentities'][0]['Manifest']['OS']['Info']['Path']]
    return Volume(Archive(url, _member(url, image), image[1]))


def fetch(url, files, output):
    """files: path on the OS volume -> SHA-256. Writes the missing ones to output/<name> and returns that directory."""
    todo = {p: h for p, h in files.items()
            if not (output / p.rsplit('/', 1)[1]).is_file()
            or hashlib.sha256((output / p.rsplit('/', 1)[1]).read_bytes()).hexdigest() != h}
    if todo:
        output.mkdir(parents=True, exist_ok=True)
        volume = os_volume(url)
        for path, digest in todo.items():
            data = volume.read(path)
            if hashlib.sha256(data).hexdigest() != digest:
                raise SystemExit(f'{path}: unexpected content in {url}')
            (output / path.rsplit('/', 1)[1]).write_bytes(data)
    return output
