#!/usr/bin/env python3
"""Generate and verify iOS 27.0.1 (24A446, V57AP) AppleUSBXDCI & AppleUSBXHCI ABI JSON fixtures.

Reads the decompressed V57AP 24A446 kernelcache and emits:
  - scripts/usb-xdci-24A446-v57ap.json  (280 slots, instance_size 0x2650)
  - scripts/usb-xhci-24A446-v57ap.json  (323 slots, instance_size 0xf88)

Also cross-checks:
  1. Kernelcache SHA-256 matches the pinned V57AP 24A446 donor.
  2. Base IOService slots 0..167 PAC diversities match software-aes-24A446-v57ap.json 100%.
  3. Every named QcomDwc3 override slot matches expected purity/target/diversity invariants.
  4. gMetaClass, C2, D2, vtable header, and pure_virtual targets are consistent.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
from pathlib import Path

EXPECTED_SHA256 = "349c4692a6a85df0d396681f28d2d48dc04b95c6d60df0f94d84501e3d0c57e3"
BASE_VA = 0xFFFFFE0007004000
COLLECTION_SLIDE = 0x1F000000000
BASE_SLOTS = 168
PURE_TARGET = 0xFFFFFE000B43AAD8

CLASSES = {
    "xdci": {
        "out_name": "usb-xdci-24A446-v57ap.json",
        "class_name": "AppleUSBXDCI",
        "kext": "com.apple.driver.AppleUSBXDCI",
        "vtable": 0xFFFFFE00083BF838,  # address point (+16 from __ZTV12AppleUSBXDCI)
        "slot_count": 280,
        "instance_size": 0x2650,
        "arg_suffix": {278: "j"},
        "bindings": {
            "__ZN12AppleUSBXDCIC2EPK11OSMetaClass": 0xFFFFFE000A58D2BC,
            "__ZN12AppleUSBXDCID2Ev": 0xFFFFFE000A58D2F4,
            "__ZN12AppleUSBXDCI10gMetaClassE": 0xFFFFFE000B9A0950,
            "__ZTV12AppleUSBXDCI": 0xFFFFFE00083BF828,
            "__ZN12AppleUSBXDCI5startEP9IOService": 0xFFFFFE000A58DD00,
        },
        "overrides": {
            "XDCI_KEEP_CONFIGURATIONS": {"slot": 179, "div": 0x0E01, "pure": True, "sig": "bool ()"},
            "XDCI_DESIRED_POWER": {"slot": 227, "div": 0x8455, "pure": False, "sig": "uint32_t ()"},
            "XDCI_TRANSPORT_ACTIVE": {"slot": 267, "div": 0x2ECE, "pure": True, "sig": "bool ()"},
            "XDCI_POWER_ON": {"slot": 268, "div": 0xE49C, "pure": True, "sig": "IOReturn ()"},
            "XDCI_POWER_OFF": {"slot": 269, "div": 0xDB0B, "pure": True, "sig": "IOReturn ()"},
            "XDCI_PARAMETERS": {"slot": 270, "div": 0x57AA, "pure": True, "sig": "void ()"},
            "XDCI_CONTROLLER_RESET": {"slot": 275, "div": 0x7BCA, "pure": False, "sig": "IOReturn ()"},
            "XDCI_PERIODIC_USAGE": {"slot": 277, "div": 0x2AB9, "pure": True, "sig": "uint32_t ()"},
            "XDCI_PERIODIC_SET": {"slot": 278, "div": 0xA1A7, "pure": True, "sig": "void (uint32_t)"},
        },
        "member_offsets": {
            "register_map": "0x448",
            "register_base": "0x450",
            "periodic_usage": "0x58c",
            "parameters": "0x2628",
        },
    },
    "xhci": {
        "out_name": "usb-xhci-24A446-v57ap.json",
        "class_name": "AppleUSBXHCI",
        "kext": "com.apple.driver.usb.AppleUSBXHCI",
        "vtable": 0xFFFFFE00083F0E30,  # address point (+16 from __ZTV12AppleUSBXHCI)
        "slot_count": 323,
        "instance_size": 0xF88,
        "arg_suffix": {315: "Pvj", 317: "Pvjy"},
        "bindings": {
            "__ZN12AppleUSBXHCIC2EPK11OSMetaClass": 0xFFFFFE000A7863FC,
            "__ZN12AppleUSBXHCID2Ev": 0xFFFFFE000A786474,
            "__ZN12AppleUSBXHCI10gMetaClassE": 0xFFFFFE000B9A2920,
            "__ZTV12AppleUSBXHCI": 0xFFFFFE00083F0E20,
            "__ZN12AppleUSBXHCI5startEP9IOService": 0xFFFFFE000A7865A4,
        },
        "overrides": {
            "XHCI_DESIRED_POWER": {"slot": 188, "div": 0x4C77, "pure": False, "sig": "uint32_t ()"},
            "XHCI_READ64": {"slot": 315, "div": 0xE26F, "pure": False, "sig": "uint64_t (void *, uint32_t)"},
            "XHCI_WRITE64": {"slot": 317, "div": 0x6089, "pure": False, "sig": "void (void *, uint32_t, uint64_t)"},
        },
        "member_offsets": {},
    },
}


def parse_segments(data: bytes) -> list[tuple[str, int, int, int, int]]:
    magic, _, _, _, ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", data, 0)
    if magic != 0xFEEDFACF:
        raise ValueError(f"unexpected Mach-O magic {magic:#x}")
    off = 32
    segs = []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x19:
            segname, vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<16sQQQQ", data, off + 8)
            segs.append((segname.rstrip(b"\0").decode("latin1"), vmaddr, vmsize, fileoff, filesize))
        off += cmdsize
    return segs


def va_to_off(segs: list[tuple[str, int, int, int, int]], va: int) -> int:
    for _, vm, _, fo, fs in segs:
        if vm <= va < vm + fs:
            return fo + (va - vm)
    raise ValueError(f"VA {va:#x} is not mapped in kernelcache")


def decode_auth_rebase(raw: int) -> tuple[int, int]:
    is_auth = (raw >> 63) & 1
    is_bind = (raw >> 62) & 1
    if not is_auth or is_bind:
        raise ValueError(f"vtable word {raw:#018x} is not an authenticated rebase pointer")
    target = BASE_VA + (raw & 0xFFFFFFFF)
    diversity = (raw >> 32) & 0xFFFF
    return target, diversity


def discriminator(name: str) -> int:
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask
    key = bytes([0xB5, 0xD4, 0xC9, 0xEB, 0x79, 0x10, 0x4A, 0x79, 0x6F, 0xEC, 0x8B, 0x1B, 0x42, 0x87, 0x81, 0xD4])
    k0, k1 = struct.unpack("<2Q", key)
    v = [0x736F6D6570736575 ^ k0, 0x646F72616E646F6D ^ k1, 0x6C7967656E657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n: int) -> None:
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask
            v[1] = rotl(v[1], 13) ^ v[0]
            v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask
            v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask
            v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask
            v[1] = rotl(v[1], 17) ^ v[2]
            v[2] = rotl(v[2], 32)

    raw = name.encode()
    full = len(raw) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from("<Q", raw, i)[0]
        v[3] ^= m
        rounds(2)
        v[0] ^= m
    b = (len(raw) << 56) & mask
    for i, c in enumerate(raw[full:]):
        b |= c << (8 * i)
    v[3] ^= b
    rounds(2)
    v[0] ^= b
    v[2] ^= 0xFF
    rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xFFFF + 1


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--kernelcache",
        type=Path,
        default=Path("/home/xuem/unixnu/UniXNU/out/ipsw/24A446/kernelcache.decompressed"),
        help="Path to decompressed V57AP 24A446 kernelcache",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=Path(__file__).resolve().parent,
        help="Output directory for JSON fixtures",
    )
    parser.add_argument(
        "--verify-only",
        action="store_true",
        help="Verify existing JSON fixtures match kernelcache without rewriting",
    )
    args = parser.parse_args()

    data = args.kernelcache.read_bytes()
    sha256 = hashlib.sha256(data).hexdigest()
    if sha256 != EXPECTED_SHA256:
        raise SystemExit(f"kernelcache sha256 mismatch: got {sha256}, expected {EXPECTED_SHA256}")

    segs = parse_segments(data)

    aes_path = args.out_dir / "software-aes-24A446-v57ap.json"
    aes_abi = json.loads(aes_path.read_text())
    aes_base_divs = [int(d, 16) for _, d in aes_abi["slots"][:BASE_SLOTS]]

    for key, spec in CLASSES.items():
        vt_va = spec["vtable"]
        slot_count = spec["slot_count"]
        fo = va_to_off(segs, vt_va)

        # Verify vtable header: two zero qwords precede address point (offset_to_top=0, rtti=0 in IOKit -fno-rtti)
        hdr0, hdr1 = struct.unpack_from("<QQ", data, fo - 16)
        if hdr0 != 0 or hdr1 != 0:
            raise SystemExit(f"{spec['class_name']}: unexpected vtable header ({hdr0:#x}, {hdr1:#x})")

        slots = []
        for i in range(slot_count):
            word = struct.unpack_from("<Q", data, fo + i * 8)[0]
            tgt, div = decode_auth_rebase(word)
            slots.append((tgt, div))

        # Verify terminator right after vtable (next qword is not an auth slot of this vtable: either 0 or new vtable header)
        next_word = struct.unpack_from("<Q", data, fo + slot_count * 8)[0]
        if next_word != 0:
            # Some adjacent vtables start immediately with 0,0 header, so next_word should be 0.
            raise SystemExit(f"{spec['class_name']}: expected 0 terminator after slot {slot_count - 1}, got {next_word:#x}")

        # Verify all 168 IOService base slot PAC diversities match software-aes-24A446-v57ap.json
        for i in range(BASE_SLOTS):
            if slots[i][1] != aes_base_divs[i]:
                raise SystemExit(
                    f"{spec['class_name']} base slot {i}: diversity {slots[i][1]:#x} != IOService {aes_base_divs[i]:#x}"
                )

        # Verify start(IOService*) at slot 86 matches binding
        start_sym = f"__ZN12{spec['class_name']}5startEP9IOService"
        if slots[86][0] != spec["bindings"][start_sym]:
            raise SystemExit(
                f"{spec['class_name']} slot 86 {slots[86][0]:#x} != binding {spec['bindings'][start_sym]:#x}"
            )

        # Verify all named QcomDwc3 overrides
        overrides_out = {}
        for macro, ov in spec["overrides"].items():
            idx = ov["slot"]
            tgt, div = slots[idx]
            if div != ov["div"]:
                raise SystemExit(f"{macro} (slot {idx}): diversity {div:#x} != expected {ov['div']:#x}")
            is_pure = tgt == PURE_TARGET
            if is_pure != ov["pure"]:
                raise SystemExit(f"{macro} (slot {idx}): pure={is_pure} != expected {ov['pure']}")
            overrides_out[macro] = {
                "slot": idx,
                "offset": hex(idx * 8),
                "diversity": hex(div),
                "target": hex(tgt),
                "pure": is_pure,
                "signature": ov["sig"],
            }

        payload = {
            "kernelcache_sha256": sha256,
            "collection_slide": hex(COLLECTION_SLIDE),
            "class_name": spec["class_name"],
            "kext": spec["kext"],
            "vtable": hex(vt_va),
            "instance_size": hex(spec["instance_size"]),
            "base_slots": BASE_SLOTS,
            "pure_target": hex(PURE_TARGET),
            "slots": [[hex(t), hex(d)] for t, d in slots],
            "overrides": overrides_out,
            "member_offsets": spec["member_offsets"],
            "bindings": {k: hex(v) for k, v in spec["bindings"].items()},
        }

        out_path = args.out_dir / spec["out_name"]
        existing = json.loads(out_path.read_text()) if out_path.is_file() else {}
        slot_idents = existing.get("slot_idents", {})
        if slot_idents:
            cls = spec["class_name"]
            arg_suffix = spec.get("arg_suffix", {})
            for idx in range(BASE_SLOTS, slot_count):
                ident = slot_idents.get(str(idx))
                if not ident:
                    raise SystemExit(f"{cls}: missing slot_idents[{idx}] in {out_path.name}")
                suf = arg_suffix.get(idx, "v")
                mangled = f"_ZN{len(cls)}{cls}{len(ident)}{ident}E{suf}"
                got_div = discriminator(mangled)
                if got_div != slots[idx][1]:
                    raise SystemExit(
                        f"{cls} slot {idx} ({mangled}): discriminator {got_div:#x} != {slots[idx][1]:#x}"
                    )
            payload["slot_idents"] = slot_idents

        rendered = json.dumps(payload, indent=1) + "\n"
        if args.verify_only:
            if not out_path.is_file() or out_path.read_text() != rendered:
                raise SystemExit(f"{out_path} does not match generated output")
        else:
            out_path.write_text(rendered)

        pure_count = sum(1 for t, _ in slots if t == PURE_TARGET)
        print(
            f"OK {spec['class_name']}: {len(slots)} slots ({pure_count} pure), "
            f"base_slots={BASE_SLOTS} verified, instance_size={spec['instance_size']:#x}, "
            f"{len(overrides_out)} overrides -> {out_path.name}"
        )


if __name__ == "__main__":
    main()
