#!/usr/bin/env python3
"""Verify disk-only startup and fail-stop behavior on the portable PC profile."""

import argparse
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import zlib

from portable_boot import PC_DISK_PREFIX, PREFIX, capture, qemu_command, verify


SECTOR = 512
PAYLOAD_MAX = 0x10000
PACKER = Path(__file__).resolve().parents[1] / "tools/mk_portable_pc_disk.py"


def boot_args(qemu: str, nm: str, image: Path, elf: Path, fault: bool) -> argparse.Namespace:
    return argparse.Namespace(arch="x86_64", qemu=qemu, nm=nm, disk_image=str(image),
                              boot_sector=None, kernel=str(elf), fault=fault)


def check_good(args: argparse.Namespace, image: Path, elf: Path, fault: bool) -> None:
    guest = boot_args(args.qemu, args.nm, image, elf, fault)
    command = qemu_command(guest)
    if "-kernel" in command or any(option.startswith("loader,") for option in command):
        raise RuntimeError("disk case still injects the kernel")
    lines = capture(command)
    try:
        verify(guest, lines)
    except RuntimeError as error:
        raise RuntimeError(f"{image.name}: {error}\n" + "\n".join(lines)) from error
    print(f"portable PC disk: {image.name}: PASS")


def check_failure(args: argparse.Namespace, image: Path, reason: str, memory: str) -> None:
    guest = boot_args(args.qemu, args.nm, image, args.kernel, False)
    # Keep watching briefly after the error to catch a fallthrough into the kernel.
    lines = capture(qemu_command(guest, memory), settle_after_terminal=0.2)
    events = [line for line in lines if line.startswith((PC_DISK_PREFIX, PREFIX))]
    if events != [PC_DISK_PREFIX + "failed: " + reason]:
        raise RuntimeError(f"{image.name}: expected loader failure ({reason})\n" + "\n".join(lines))
    print(f"portable PC disk: {image.name}: PASS")


def replaced(image: bytes, offset: int, replacement: bytes) -> bytes:
    return image[:offset] + replacement + image[offset + len(replacement):]


def check_packer(args: argparse.Namespace, tmp: Path) -> None:
    elf = args.kernel.read_bytes()
    phoff = struct.unpack_from("<Q", elf, 32)[0]
    data_header = phoff + struct.unpack_from("<H", elf, 54)[0]
    # The linked data segment includes the NOLOAD stack in its memory span.
    offset, _, paddr, filesz, _ = struct.unpack_from("<5Q", elf, data_header + 8)
    oversized_memsz = 0x400000 - paddr + 1
    cases = (
        ("missing-init-byte", elf[:offset + filesz - 1],
         "ELF load segment outside the image or link window"),
        ("oversize-memory-span", replaced(elf, data_header + 40, struct.pack("<Q", oversized_memsz)),
         "ELF load segment outside the image or link window"),
        ("wrong-elf-entry", replaced(elf, 24, struct.pack("<Q", 0x200001)),
         "unexpected ELF entry"),
    )
    for name, data, reason in cases:
        source = tmp / (name + ".elf")
        image = tmp / (name + ".img")
        source.write_bytes(data)
        result = subprocess.run(
            [sys.executable, "-B", str(PACKER), str(args.bootstrap), str(source), str(image),
             "--base", "0x200000", "--limit", "0x400000"],
            capture_output=True, text=True, timeout=8,
        )
        if result.returncode != 1 or reason not in result.stderr or image.exists():
            raise RuntimeError(f"{name}: packer did not reject input as expected\n{result.stderr}")
        print(f"portable PC disk packer: {name}: PASS")


def test_images(args: argparse.Namespace) -> None:
    bootstrap = args.bootstrap.read_bytes()
    normal = args.image.read_bytes()
    fault = args.fault_image.read_bytes()
    header = len(bootstrap)
    payload = header + SECTOR
    if (not normal.startswith(bootstrap) or not fault.startswith(bootstrap)
            or normal[payload:] == fault[payload:]):
        raise RuntimeError("positive cases must use the same bootstrap and different disk payloads")
    check_good(args, args.image, args.kernel, False)
    check_good(args, args.fault_image, args.fault, True)

    cases = (
        ("short-bootstrap", normal[:header - SECTOR], "bootstrap", "32M"),
        ("missing-header", normal[:header], "kernel read", "32M"),
        ("short-payload", normal[:-SECTOR], "kernel read", "32M"),
        ("bad-magic", replaced(normal, header, bytes(4)), "kernel header", "32M"),
        ("empty-payload", replaced(normal, header + 4, bytes(4)), "kernel header", "32M"),
        ("oversize-payload", replaced(normal, header + 4, struct.pack("<I", PAYLOAD_MAX + 1)),
         "kernel header", "32M"),
        ("bad-crc", replaced(normal, payload, bytes([normal[payload] ^ 1])), "kernel checksum", "32M"),
        ("small-ram", normal, "RAM layout", "4M"),
    )
    with TemporaryDirectory(prefix="mini-os-pc-disk-") as tmp:
        scratch = Path(tmp)
        check_packer(args, scratch)

        # Exercise the last byte of the real-mode transfer window, not just
        # the shorter current ELF payload. This padding is test-image data.
        file_bytes = struct.unpack_from("<I", normal, header + 4)[0]
        if file_bytes < PAYLOAD_MAX:
            exact_limit = normal[payload:payload + file_bytes].ljust(PAYLOAD_MAX - 1, b"\0") + b"\x7f"
        else:
            exact_limit = normal[payload:payload + file_bytes]
        max_image = scratch / "capacity-payload.img"
        max_image.write_bytes(replaced(normal[:payload], header + 4,
                                       struct.pack("<II", len(exact_limit), zlib.crc32(exact_limit)))
                              + exact_limit)
        check_good(args, max_image, args.kernel, False)

        for name, data, reason, memory in cases:
            image = scratch / (name + ".img")
            image.write_bytes(data)
            check_failure(args, image, reason, memory)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu")
    parser.add_argument("nm")
    for name in ("bootstrap", "image", "fault_image", "kernel", "fault"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    try:
        test_images(args)
    except (OSError, RuntimeError, struct.error, subprocess.SubprocessError) as error:
        print(f"portable PC disk: {error}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
