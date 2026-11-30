#!/usr/bin/env python3
"""Pack the linked x86-64 portable kernel into its BIOS boot disk."""

import argparse
from pathlib import Path
import re
import struct
import zlib


ELF_HEADER = struct.Struct("<16sHHIQQQIHHHHHH")
ELF_PROGRAM_HEADER = struct.Struct("<IIQQQQQQ")


def read_layout() -> dict[str, int]:
    path = Path(__file__).resolve().parents[1] / "OS_src/portable/platform/pc/disk_layout.def"
    values = {}
    for line in path.read_text(encoding="ascii").splitlines():
        match = re.fullmatch(r"DISK_CONST\((\w+), (0x[0-9a-f]+|[0-9]+)\)", line)
        if not match or match[1] in values:
            raise ValueError(f"invalid disk layout constant: {line}")
        values[match[1]] = int(match[2], 0)
    return values


def kernel_payload(elf: bytes, base: int, limit: int, max_bytes: int) -> bytearray:
    if len(elf) < ELF_HEADER.size:
        raise ValueError("truncated ELF header")
    ident, kind, machine, version, entry, phoff, _, _, ehsize, phsize, phnum, _, _, _ = (
        ELF_HEADER.unpack_from(elf)
    )
    if ident[:7] != b"\x7fELF\x02\x01\x01" or (kind, machine, version) != (2, 62, 1):
        raise ValueError("expected a little-endian x86-64 executable ELF")
    if entry != base or ehsize != ELF_HEADER.size or phsize != ELF_PROGRAM_HEADER.size:
        raise ValueError("unexpected ELF entry or header size")
    if phnum == 0 or phoff < ehsize or phoff + phnum * phsize > len(elf):
        raise ValueError("invalid ELF program header span")

    segments = []
    payload_end = base
    has_entry = False
    for index in range(phnum):
        p_type, flags, offset, vaddr, paddr, filesz, memsz, _ = ELF_PROGRAM_HEADER.unpack_from(
            elf, phoff + index * phsize
        )
        if p_type != 1:  # The freestanding kernel linker script emits only PT_LOAD.
            raise ValueError("unsupported ELF program header type")
        if (paddr != vaddr or not base <= paddr < paddr + memsz <= limit
                or filesz > memsz or offset + filesz > len(elf)):
            raise ValueError("ELF load segment outside the image or link window")
        segments.append((paddr, memsz, offset, filesz))
        if filesz:
            payload_end = max(payload_end, paddr + filesz)
            has_entry |= paddr == entry and bool(flags & 1)
    if not has_entry or payload_end - base > max_bytes:
        raise ValueError("ELF entry missing or initialized image too large for the staging buffer")

    payload = bytearray(payload_end - base)
    previous_end = base
    for paddr, memsz, offset, filesz in sorted(segments):
        if paddr < previous_end:
            raise ValueError("ELF load segments overlap")
        if filesz:
            start = paddr - base
            payload[start:start + filesz] = elf[offset:offset + filesz]
        previous_end = paddr + memsz
    return payload


def disk_image(bootstrap: bytes, elf: bytes, base: int, limit: int) -> bytes:
    layout = read_layout()
    sector = layout["PC_DISK_SECTOR_BYTES"]
    if (len(bootstrap) != layout["PC_BOOTSTRAP_SECTORS"] * sector
            or bootstrap[sector - 2:sector] != b"\x55\xaa"):
        raise ValueError("invalid PC bootstrap length or boot signature")
    payload = kernel_payload(elf, base, limit, layout["PC_DISK_MAX_BYTES"])
    header = bytearray(sector)
    struct.pack_into("<I", header, layout["PC_DISK_MAGIC_OFF"], layout["PC_DISK_MAGIC"])
    struct.pack_into("<I", header, layout["PC_DISK_BYTES_OFF"], len(payload))
    struct.pack_into("<I", header, layout["PC_DISK_CRC_OFF"], zlib.crc32(payload))
    return bootstrap + header + payload + bytes(-len(payload) % sector)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bootstrap", type=Path)
    parser.add_argument("kernel", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--base", type=lambda value: int(value, 0), required=True)
    parser.add_argument("--limit", type=lambda value: int(value, 0), required=True)
    args = parser.parse_args()
    try:
        args.output.write_bytes(disk_image(args.bootstrap.read_bytes(), args.kernel.read_bytes(),
                                           args.base, args.limit))
    except (OSError, ValueError, KeyError, struct.error) as error:
        parser.exit(1, f"portable PC disk: {error}\n")


if __name__ == "__main__":
    main()
