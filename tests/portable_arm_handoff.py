#!/usr/bin/env python3
"""Exercise the AArch64 entry ABI with a synthetic loader, not a disk boot."""

import argparse
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

from portable_boot import PREFIX, capture, qemu_command, symbols, verify


ENTRY_LOG = "aarch64 virt disk entry"
ARG = 0x40100000
PAGE = 4096
RECORD = 0x40410000
DTB = 0x40500000
EFI_RESERVED = (0x40600000, 0x40602000)
FDT_RESERVED = (0x40700000, 0x40702000)
DESCRIBED_END = 0x41000000


def span_list(spans: list[tuple[int, int]]) -> bytes:
    parts = b"".join(struct.pack("<QQ", begin, end) for begin, end in spans)
    return struct.pack("<II", len(spans), 0) + parts.ljust(32 * 16, b"\0")


def record(image: tuple[int, int], dtb: int, dtb_bytes: int, *, own_image: bool = True) -> bytes:
    # Fixed v1 bytes, independent of the C record codec.
    wire = struct.pack("<4sIIIQQ", b"ABHF", 1, 1592, 0, dtb, dtb_bytes)
    wire += span_list([(image[0], DESCRIBED_END)] + ([(dtb, dtb + PAGE)] if dtb >= DESCRIBED_END else []))
    wire += span_list([EFI_RESERVED])
    live = [image] if own_image else []
    wire += span_list(live + [(RECORD, RECORD + PAGE), (dtb, dtb + PAGE)])
    return wire.ljust(PAGE, b"\0")


def fdt() -> bytes:
    strings = b"#address-cells\0#size-cells\0device_type\0reg\0"

    def padded(data: bytes) -> bytes:
        return data + bytes(-len(data) % 4)

    def prop(name: bytes, data: bytes) -> bytes:
        return struct.pack(">III", 3, len(data), strings.index(name + b"\0")) + padded(data)

    start, end_node, end_tree = (struct.pack(">I", token) for token in (1, 2, 9))
    cells = struct.pack(">I", 2)
    # The FDT claims MORE RAM than the normalized handoff. Only the header's
    # explicit reservation is allowed to change the final usable intervals.
    tree = (start + bytes(4) + prop(b"#address-cells", cells) + prop(b"#size-cells", cells)
            + start + padded(b"memory@40000000\0") + prop(b"device_type", b"memory\0")
            + prop(b"reg", struct.pack(">QQ", 0x40000000, 0x02000000))
            + end_node + end_node + end_tree)
    reservations = struct.pack(">QQQQ", FDT_RESERVED[0], FDT_RESERVED[1] - FDT_RESERVED[0], 0, 0)
    start_tree = 40 + len(reservations)
    start_strings = start_tree + len(tree)
    header = struct.pack(">10I", 0xd00dfeed, start_strings + len(strings), start_tree,
                         start_strings, 40, 17, 16, 0, len(strings), len(tree))
    return header + reservations + tree + strings


def boot(args: argparse.Namespace, temp: Path, name: str, elf: Path, dt: bytes,
         wire: bytes, *, fault: bool = False, entry_arg: int = RECORD,
         expected_error: str | None = None) -> None:
    record_file, dtb_file = temp / "record.bin", temp / "tree.dtb"
    record_file.write_bytes(wire)
    dtb_file.write_bytes(dt)

    guest = argparse.Namespace(arch="aarch64", qemu=args.qemu, nm=args.nm,
                              kernel=str(elf), disk_image=None, fault=fault)
    # Use the same machine, but no cpu-num on the ELF and no direct CPU redirect.
    command = qemu_command(guest, preload_arm=False) + [
        "-bios", str(args.fixture),
        "-device", f"loader,file={elf}",
        "-device", f"loader,addr={ARG:#x},data={entry_arg:#x},data-len=8",
        "-device", f"loader,file={record_file},addr={RECORD:#x},force-raw=on",
        "-device", f"loader,file={dtb_file},addr={DTB:#x},force-raw=on",
    ]
    lines = capture(command, settle_after_terminal=0.1 if expected_error else 0)
    try:
        if expected_error:
            events = [line for line in lines if line.startswith(PREFIX)]
            if events != [PREFIX + ENTRY_LOG, PREFIX + "boot failed: " + expected_error]:
                raise RuntimeError(f"expected only the explicit-entry failure: {expected_error}")
        else:
            names = symbols(args.nm, str(elf))
            spans = [
                (names["__image_end"], RECORD), (RECORD + PAGE, DTB),
                (DTB + PAGE, EFI_RESERVED[0]), (EFI_RESERVED[1], FDT_RESERVED[0]),
                (FDT_RESERVED[1], DESCRIBED_END),
            ]
            verify(guest, lines, entry=ENTRY_LOG, spans=spans)
    except RuntimeError as error:
        raise RuntimeError(f"{name}: {error}\n" + "\n".join(lines)) from error
    print(f"portable AArch64 handoff: {name}: PASS")


def test_handoff(args: argparse.Namespace) -> None:
    names = symbols(args.nm, str(args.kernel))
    image = (names["__image_start"], names["__image_end"])
    dt = fdt()
    wire = record(image, DTB, len(dt))
    names = symbols(args.nm, str(args.fault))
    fault_wire = record((names["__image_start"], names["__image_end"]), DTB, len(dt))

    with TemporaryDirectory(prefix="mini-os-aarch64-handoff-") as scratch:
        temp = Path(scratch)
        boot(args, temp, "normal", args.kernel, dt, wire)
        boot(args, temp, "fault", args.fault, dt, fault_wire, fault=True)
        boot(args, temp, "bad-version", args.kernel, dt, wire[:4] + b"\x02" + wire[5:],
             expected_error="AArch64 boot record")
        boot(args, temp, "kernel-not-owned", args.kernel, dt, record(image, DTB, len(dt), own_image=False),
             expected_error="AArch64 image ownership")
        boot(args, temp, "invalid-DTB", args.kernel, bytes(4) + dt[4:], wire, expected_error="AArch64 DTB input")
        boot(args, temp, "unreadable-DTB", args.kernel, dt, record(image, 0x42000000, len(dt)),
             expected_error="AArch64 DTB input")
        boot(args, temp, "record-in-kernel-window", args.kernel, dt, wire, entry_arg=0x403ff000,
             expected_error="AArch64 boot record")
        boot(args, temp, "unreadable-record", args.kernel, dt, wire, entry_arg=0x42000000,
             expected_error="AArch64 boot record")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu")
    parser.add_argument("nm")
    for name in ("fixture", "kernel", "fault"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    try:
        test_handoff(args)
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        print(f"portable AArch64 handoff: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
