#!/usr/bin/env python3
"""Pack the linked x86-64 portable kernel into its BIOS boot disk."""

import argparse
from pathlib import Path
import re
import struct
import zlib

from portable_payload import X86_64, kernel_payload


def read_layout() -> dict[str, int]:
    path = Path(__file__).resolve().parents[1] / "OS_src/portable/platform/pc/disk_layout.def"
    values = {}
    for line in path.read_text(encoding="ascii").splitlines():
        match = re.fullmatch(r"DISK_CONST\((\w+), (0x[0-9a-f]+|[0-9]+)\)", line)
        if not match or match[1] in values:
            raise ValueError(f"invalid disk layout constant: {line}")
        values[match[1]] = int(match[2], 0)
    return values


def disk_image(bootstrap: bytes, elf: bytes, base: int, limit: int) -> bytes:
    layout = read_layout()
    sector = layout["PC_DISK_SECTOR_BYTES"]
    if (len(bootstrap) != layout["PC_BOOTSTRAP_SECTORS"] * sector
            or bootstrap[sector - 2:sector] != b"\x55\xaa"):
        raise ValueError("invalid PC bootstrap length or boot signature")
    payload = kernel_payload(elf, base, limit, layout["PC_DISK_MAX_BYTES"], X86_64)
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
