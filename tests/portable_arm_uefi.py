#!/usr/bin/env python3
"""Run and verify the AArch64 UEFI disk boot on the pinned virt profile."""

import argparse
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import zlib

from portable_boot import PREFIX, capture, verify

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from mk_portable_arm_uefi import arm_payload, write_image


UEFI = "MINI_OS_ARM_UEFI: "
MAP = "MINI_OS_ARM_EFI_MAP: "
DTB_RESERVATION = "MINI_OS_ARM_DTB_RESERVED: "
ENTRY = "aarch64 virt disk entry"
RAM_START, RAM_END = 0x40000000, 0x48000000
KERNEL_START, KERNEL_LIMIT = 0x40200000, 0x40400000
PAYLOAD_MAX = 65536
SECTOR = 512


def qemu(args: argparse.Namespace, image: Path | None, *, acpi: str = "off",
         dtb: Path | None = None, decoy: Path | None = None, dump: Path | None = None) -> list[str]:
    machine = f"virt-11.1,secure=off,virtualization=off,acpi={acpi}"
    if dump:
        if "," in str(dump):
            raise ValueError("QEMU DTB paths cannot contain a comma")
        machine += f",dumpdtb={dump}"
    command = [
        args.qemu, "-accel", "tcg", "-M", machine, "-cpu", "cortex-a57", "-smp", "1",
        "-m", "128M", "-display", "none", "-serial", "stdio", "-monitor", "none", "-nic", "none",
        "-no-reboot", "-no-shutdown", "-bios", args.firmware,
    ]
    if dtb:
        command += ["-dtb", str(dtb)]
    for index, disk in enumerate((image, decoy), 1):
        if disk:
            if "," in str(disk):
                raise ValueError("QEMU disk paths cannot contain a comma")
            command += ["-drive", f"if=none,id=esp{index},file={disk},format=raw,readonly=on",
                        "-device", f"virtio-blk-pci,drive=esp{index},bootindex={index}"]
    return command


def check_gpt_and_loader(path: Path, expected_loader: bytes) -> None:
    """Independently check both GPTs and follow the generated BOOTAA64.EFI chain."""
    with path.open("rb") as disk:
        def read(lba: int, size: int = SECTOR) -> bytes:
            disk.seek(lba * SECTOR)
            data = disk.read(size)
            if len(data) != size:
                raise RuntimeError("truncated disk")
            return data

        def gpt(lba: int, alternate: int) -> bytes:
            header = read(lba)
            signature, revision, size, crc = struct.unpack_from("<8sIII", header)
            here, other = struct.unpack_from("<QQ", header, 24)
            table, count, stride, expected_crc = struct.unpack_from("<QIII", header, 72)
            if ((signature, revision, here, other, count, stride)
                    != (b"EFI PART", 0x10000, lba, alternate, 128, 128)
                    or not 92 <= size <= SECTOR
                    or zlib.crc32(header[:16] + bytes(4) + header[20:size]) != crc):
                raise RuntimeError("invalid GPT header")
            entries = read(table, count * stride)
            if zlib.crc32(entries) != expected_crc:
                raise RuntimeError("invalid GPT array")
            return entries

        last = path.stat().st_size // SECTOR - 1
        primary = gpt(1, last)
        if primary != gpt(last, 1):
            raise RuntimeError("GPT copies disagree")
        start, finish = struct.unpack_from("<QQ", primary, 32)
        bpb = read(start)
        bytes_per_sector, sectors_per_cluster, reserved, copies = struct.unpack_from("<HBHB", bpb, 11)
        fat_sectors, _, _, root = struct.unpack_from("<IHHI", bpb, 36)
        if (bytes_per_sector, sectors_per_cluster, copies) != (SECTOR, 1, 2):
            raise RuntimeError("unexpected boot volume geometry")
        fat = read(start + reserved, fat_sectors * SECTOR)
        if fat != read(start + reserved + fat_sectors, len(fat)):
            raise RuntimeError("FAT copies disagree")
        data = start + reserved + copies * fat_sectors

        def cluster(n: int) -> bytes:
            if n < 2 or data + n - 2 > finish:
                raise RuntimeError("cluster outside the ESP")
            return read(data + n - 2)

        location = root
        for name in (b"EFI        ", b"BOOT       ", b"BOOTAA64EFI"):
            directory = cluster(location)
            for i in range(0, SECTOR, 32):
                if directory[i:i + 11] == name:
                    high = struct.unpack_from("<H", directory, i + 20)[0]
                    low, length = struct.unpack_from("<HI", directory, i + 26)
                    location = (high << 16) | low
                    break
            else:
                raise RuntimeError(f"ESP entry missing: {name!r}")
        if length != len(expected_loader):
            raise RuntimeError("unexpected EFI application length")
        loaded = bytearray()
        count = (length + SECTOR - 1) // SECTOR
        for _ in range(count):
            loaded += cluster(location)
            location = struct.unpack_from("<I", fat, location * 4)[0] & 0x0fffffff
        if location < 0x0ffffff8 or loaded[:length] != expected_loader:
            raise RuntimeError("boot disks do not contain the expected EFI executable")


def parse_hex(lines: list[str], prefix: str, arity: int) -> list[tuple[int, ...]]:
    records = []
    for line in lines:
        if line.startswith(prefix):
            values = tuple(int(word, 16) for word in line[len(prefix):].split())
            if len(values) != arity:
                raise RuntimeError(f"invalid boot diagnostic: {line}")
            records.append(values)
    return records


def expected_map(lines: list[str]) -> list[tuple[int, int]]:
    ordinary = []
    excluded = 0x8000000000000000 | 0x40000 | 0x20000 | 0x8000 | 0x3000
    rows = parse_hex(lines, MAP, 4)
    if len(rows) < 2 or not any(kind == 5 and attr >> 63 for kind, _, _, attr in rows):
        raise RuntimeError("expected the actual accepted EFI map, including runtime code")
    for kind, begin, pages, attr in rows:
        if kind == 7 and not (attr & excluded):
            ordinary.append((begin, begin + pages * 4096))
    merged = []
    for begin, end in sorted(ordinary):
        if merged and merged[-1][1] == begin:
            merged[-1] = (merged[-1][0], end)
        else:
            merged.append((begin, end))
    for cut_begin, cut_end in parse_hex(lines, DTB_RESERVATION, 2):
        remaining = []
        for begin, end in merged:
            if cut_end <= begin or end <= cut_begin:
                remaining.append((begin, end))
            else:
                if begin < cut_begin:
                    remaining.append((begin, cut_begin))
                if cut_end < end:
                    remaining.append((cut_end, end))
        merged = remaining
    return merged


def check_boot(args: argparse.Namespace, name: str, disk: Path, elf: Path, *,
               fault: bool = False, stale: bool = False) -> None:
    command = qemu(args, disk)
    if "-kernel" in command or any(option.startswith("loader,") for option in command):
        raise RuntimeError("UEFI boot case still injects the kernel")
    lines = capture(command)
    try:
        events = [line for line in lines if line.startswith((UEFI, PREFIX))]
        loader = [UEFI + "retrying stale MapKey"] if stale else []
        loader.append(UEFI + "boot services exited")
        if events[:len(loader) + 1] != loader + [PREFIX + ENTRY]:
            raise RuntimeError("missing or out-of-order UEFI handoff")
        spans = [(begin, end) for begin, end in parse_hex(lines, PREFIX + "usable ", 2)]
        previous = RAM_START - 1
        for begin, end in spans:
            if not RAM_START <= begin < end <= RAM_END or previous >= begin or (
                    begin < KERNEL_LIMIT and KERNEL_START < end):
                raise RuntimeError("out-of-bounds or overlapping usable RAM")
            previous = end
        if not spans or sum(end - begin for begin, end in spans) >= RAM_END - RAM_START - (
                KERNEL_LIMIT - KERNEL_START):
            raise RuntimeError("EFI reservations were not reflected in the kernel map")
        if stale and spans != expected_map(lines):
            raise RuntimeError("kernel did not consume the map accepted by the retry")
        guest = argparse.Namespace(arch="aarch64", nm=args.nm, kernel=str(elf),
                                  disk_image=None, fault=fault)
        verify(guest, lines, entry=ENTRY, spans=spans)
    except (RuntimeError, ValueError) as error:
        raise RuntimeError(f"{name}: {error}\n" + "\n".join(lines)) from error
    print(f"portable AArch64 UEFI: {name}: PASS", flush=True)


def check_failure(args: argparse.Namespace, disk: Path, reason: str, **options) -> None:
    lines = capture(qemu(args, disk, **options), settle_after_terminal=0.2)
    events = [line for line in lines if line.startswith((UEFI, PREFIX))]
    if events != [UEFI + "failed: " + reason]:
        raise RuntimeError(f"{disk.name}: expected loader failure ({reason})\n" + "\n".join(lines))
    print(f"portable AArch64 UEFI: {disk.name} ({reason}): PASS", flush=True)


def test(args: argparse.Namespace) -> None:
    loader = args.loader.read_bytes()
    payload = arm_payload(args.kernel.read_bytes(), KERNEL_START, KERNEL_LIMIT, PAYLOAD_MAX)
    check_gpt_and_loader(args.image, loader)
    check_gpt_and_loader(args.fault_image, loader)
    check_boot(args, "disk boot", args.image, args.kernel)
    check_boot(args, "disk fault kernel", args.fault_image, args.fault, fault=True)

    with TemporaryDirectory(prefix="mini-os-aarch64-uefi-") as folder:
        temp = Path(folder)
        stale = temp / "stale-key.img"
        write_image(stale, args.stale_loader.read_bytes(), payload)
        check_boot(args, "stale MapKey", stale, args.kernel, stale=True)

        decoy = temp / "decoy.img"
        write_image(decoy, None, payload)
        missing = temp / "missing-kernel.img"
        write_image(missing, loader, None)
        check_failure(args, missing, "kernel file", decoy=decoy)

        cases = (
            ("wrong-kernel", b"MOS1" + payload[4:], "kernel header"),
            ("oversized-kernel", payload[:4] + struct.pack("<I", PAYLOAD_MAX + 1) + payload[8:], "kernel length"),
            ("short-kernel", payload[:-1], "kernel read"),
            ("extra-kernel-bytes", payload + bytes(1), "kernel read"),
            ("corrupt-kernel", payload[:-1] + bytes([payload[-1] ^ 1]), "kernel checksum"),
        )
        for name, contents, reason in cases:
            image = temp / f"{name}.img"
            write_image(image, loader, contents)
            check_failure(args, image, reason)

        busy = temp / "kernel-window-busy.img"
        write_image(busy, args.busy_loader.read_bytes(), payload)
        check_failure(args, busy, "kernel allocation")
        check_failure(args, args.image, "DTB unavailable", acpi="on")

        dtb = temp / "large.dtb"
        subprocess.run(qemu(args, None, dump=dtb), check=True, capture_output=True, timeout=8)
        blob = dtb.read_bytes()
        extent = 0x201000
        dtb.write_bytes((blob[:4] + struct.pack(">I", extent) + blob[8:]).ljust(extent, b"\0"))
        check_failure(args, args.image, "DTB size", dtb=dtb)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="mode", required=True)
    run, check = commands.add_parser("run"), commands.add_parser("test")
    for cmd in (run, check):
        cmd.add_argument("qemu")
        cmd.add_argument("firmware")
    run.add_argument("image", type=Path)
    check.add_argument("nm")
    for path in ("image", "fault_image", "loader", "stale_loader", "busy_loader", "kernel", "fault"):
        check.add_argument(path, type=Path)
    args = parser.parse_args()
    try:
        if args.mode == "run":
            return subprocess.call(qemu(args, args.image))
        test(args)
    except (OSError, ValueError, RuntimeError, struct.error, subprocess.SubprocessError) as error:
        print(f"portable AArch64 UEFI: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
