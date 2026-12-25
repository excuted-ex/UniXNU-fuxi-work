#!/usr/bin/env python3
"""Compare the two IOKit class sizes checked by the reference Sheng driver."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
from uuid import UUID


def registration_size(words):
    """Decode the literal fourth argument immediately before the first call."""
    if not words:
        raise ValueError("Missing registration arguments")
    upper = 0
    if words[-1] & 0xffe0001f == 0x72a00003:  # movk w3, #imm, lsl #16
        upper = ((words[-1] >> 5) & 0xffff) << 16
        words = words[:-1]
    if not words or words[-1] & 0xffe0001f != 0x52800003:  # movz w3, #imm
        raise ValueError("Unrecognized class-size expression")
    return upper | ((words[-1] >> 5) & 0xffff)


def address_argument(words, pc, reg, signed):
    """Read an adjacent ADRP/ADD pair setting the same argument register."""
    for i in range(len(words) - 1):
        adrp, add = words[i:i+2]
        if adrp & 0x9f00001f != (0x90000000 | reg):
            continue
        if add & 0xffc003ff != (0x91000000 | reg << 5 | reg):
            continue
        pages = signed(((adrp >> 5) & 0x7ffff) << 2 | ((adrp >> 29) & 3), 21)
        return ((pc+i*4) & ~4095) + (pages << 12) + ((add >> 10) & 4095)
    return None


def inspect(path, core, reference):
    sys.path.insert(0, str(core / "kits/XnuPrelink"))
    from kc_image import Image, signed

    source = reference.read_text()
    expected = {}
    for variable, name in (("parent", "ApplePMGR"), ("nubMeta", "ApplePMGRNub")):
        values = re.findall(rf"\b{variable}->getClassSize\(\)\s*!=\s*(0x[0-9a-fA-F]+)\b", source)
        if len(values) != 1:
            raise ValueError(f"Cannot identify a unique {name} size check in the reference")
        expected[name] = int(values[0], 16)

    data = path.read_bytes()
    collection = Image(data)
    entry = Image(data, collection.entries["com.apple.driver.ApplePMGR"][1])
    uuid_at, uuid_length = entry.command(0x1b)
    if uuid_length != 24:
        raise ValueError("Invalid LC_UUID")
    uuid = UUID(bytes=data[uuid_at+8:uuid_at+24])
    init, = [s for s in entry.sections if s["name"] == "__mod_init_func"]
    fixups = collection.fixups()
    sizes = {}
    local_metaclasses = {}
    parents = {}
    for slot in range(init["va"], init["va"] + init["size"], 8):
        pc = fixups[slot][0]
        words = struct.unpack("<16I", entry.read(pc, 64))
        call = next((i for i, word in enumerate(words) if word >> 26 == 0b100101), None)
        if call is None:
            continue
        args = words[:call]
        meta = address_argument(args, pc, 0, signed)
        string = address_argument(args, pc, 1, signed)
        if meta is None or string is None:
            continue
        name = entry.cstring(string)
        if not name:
            continue
        local_metaclasses[meta] = name
        if name in expected:
            if name in sizes:
                raise ValueError(f"Duplicate registration of {name}")
            sizes[name] = registration_size(args)
            parents[name] = address_argument(args, pc, 2, signed)
    if sizes.keys() != expected.keys():
        raise ValueError("Could not identify both PMGR metaclass registrations")
    return {
        "kernel_sha256": hashlib.sha256(data).hexdigest(),
        "reference_sha256": hashlib.sha256(reference.read_bytes()).hexdigest(),
        "pmgr_uuid": str(uuid),
        "reference_class_bytes": expected,
        "image_class_bytes": sizes,
        "resolved_local_superclasses": {name: local_metaclasses[parent] for name, parent in parents.items() if parent in local_metaclasses},
        "size_checks_match": sizes == expected,
        "scope": "Object size only. Method compatibility, hardware behavior and service registration are untested by this check."
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--core", type=Path, required=True)
    parser.add_argument("--reference", type=Path, required=True, help="ShengPlatformPower.cpp")
    args = parser.parse_args()
    result = inspect(args.image, args.core, args.reference)
    print(json.dumps(result, indent=2))
    return 0 if result["size_checks_match"] else 1


if __name__ == "__main__":
    sys.exit(main())
