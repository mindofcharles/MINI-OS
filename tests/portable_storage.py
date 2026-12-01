#!/usr/bin/env python3
"""Exercise the same data disk reads after BIOS or UEFI disk boot."""

import argparse
import errno
from hashlib import sha256
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

from portable_arm_uefi import (ENTRY as ARM_ENTRY, KERNEL_LIMIT, KERNEL_START, RAM_END, RAM_START,
                               UEFI, check_gpt_and_loader, parse_hex, qemu as qemu_uefi)
from portable_boot import PREFIX, capture, qemu_command, symbols, verify


STORAGE = "MINI_OS_STORAGE: "
SECTOR = 512
BLOCKS = 16
CANARY = b"\xa5" * SECTOR


def data_image(tag: str) -> bytes:
    return b"".join(sha256(f"portable-storage:{tag}:{lba}:{piece}".encode("ascii")).digest()
                    for lba in range(BLOCKS) for piece in range(SECTOR // 32))


def image_hash(path: Path) -> bytes:
    digest = sha256()
    with path.open("rb") as image:
        for chunk in iter(lambda: image.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.digest()


def attach(path: Path, name: str, slot: int, *, size: int = SECTOR, readonly: bool = True,
           legacy: bool = False, error: Path | None = None) -> list[str]:
    if any(c in str(path) for c in ",:") or error is not None and any(c in str(error) for c in ",:"):
        raise ValueError("data image and blkdebug paths cannot contain a comma or colon")
    file = f"blkdebug:{error}:{path}" if error is not None else str(path)
    mode = "on" if readonly else "off"
    model = "virtio-blk-pci-transitional" if legacy else "virtio-blk-pci-non-transitional"
    return ["-drive", f"if=none,id={name},file={file},format=raw,readonly={mode}",
            "-device", f"{model},drive={name},addr={slot:#x},vectors=0,iommu_platform=off,"
            f"page-per-vq=off,modern-pio-notify=off,logical_block_size={size},"
            f"physical_block_size={size},rerror=report"]


def check_reservations(args: argparse.Namespace) -> None:
    image = symbols(args.nm, args.kernel)
    pages = {"pc_storage_pd", "pc_storage_pt"} if args.arch == "x86_64" else set()
    names = pages | {"pc_storage_disk" if args.arch == "x86_64" else "virt_storage_disk"}
    output = subprocess.run([args.nm, "--defined-only", "--print-size", args.kernel],
                            check=True, capture_output=True, text=True, timeout=8).stdout
    found = {}
    for line in output.splitlines():
        fields = line.split()
        if len(fields) == 4 and fields[-1] in names:
            address, size = (int(value, 16) for value in fields[:2])
            if not image["__image_start"] <= address < address + size <= image["__image_end"]:
                raise RuntimeError(f"{fields[-1]} is outside the reserved kernel image")
            if fields[-1] in pages and (size != 4096 or address % 4096):
                raise RuntimeError(f"{fields[-1]} is not exactly one aligned page")
            found[fields[-1]] = (address, address + size)
    spans = sorted(found.values())
    if found.keys() != names or any(a[1] > b[0] for a, b in zip(spans, spans[1:])):
        raise RuntimeError("missing or overlapping runtime page tables or DMA arena")


def boot(args: argparse.Namespace, options: list[str], machine: tuple[str, ...]) -> list[str]:
    command = qemu_command(args) if args.arch == "x86_64" else qemu_uefi(args, Path(args.disk_image))
    if machine:
        idx = command.index("-M") + 1
        command[idx] += "," + ",".join(machine)
    if "-kernel" in command or any(arg.startswith("loader,") for arg in command):
        raise RuntimeError("storage must boot the kernel from disk")
    return capture(command + options)


def memory_ranges(args: argparse.Namespace, lines: list[str]) -> list[tuple[int, int]]:
    spans = parse_hex(lines, PREFIX + "usable ", 2)
    if args.arch == "x86_64":
        image = symbols(args.nm, args.kernel)
        if len(spans) != 2 or not image["__image_end"] < spans[1][1] <= 32 * 1024 * 1024 or spans[1][1] % 4096:
            raise RuntimeError("invalid PC usable RAM")
        verify(args, lines, spans=[(0x100000, image["__image_start"]), (image["__image_end"], spans[1][1])])
    else:
        events = [line for line in lines if line.startswith((UEFI, PREFIX))]
        if events[:2] != [UEFI + "boot services exited", PREFIX + ARM_ENTRY]:
            raise RuntimeError("missing AArch64 UEFI handoff")
        previous = RAM_START - 1
        for begin, end in spans:
            if (not RAM_START <= begin < end <= RAM_END or previous >= begin or
                    begin < KERNEL_LIMIT and KERNEL_START < end or (begin | end) % 4096):
                raise RuntimeError("invalid AArch64 usable RAM")
            previous = end
        if not spans:
            raise RuntimeError("missing AArch64 usable RAM")
        guest = argparse.Namespace(arch=args.arch, nm=args.nm, kernel=args.kernel, disk_image=None, fault=False)
        verify(guest, lines, entry=ARM_ENTRY, spans=spans)
    return spans


def expected(data: bytes, error: bool = False) -> list[str]:
    def read(lba: int, count: int, status: str, payload: bytes) -> str:
        return f"read {lba:#018x} {count:#018x} {status} {payload.hex()}"

    multi = data[SECTOR:2 * SECTOR] + (CANARY if error else data[2 * SECTOR:3 * SECTOR])
    return ["open ok", f"blocks {BLOCKS:#018x}", read(0, 1, "ok", data[:SECTOR]),
            read(1, 2, "io-error" if error else "ok", multi),
            read(BLOCKS - 1, 1, "ok", data[-SECTOR:]), read(BLOCKS, 1, "range", CANARY),
            read(0, 1, "ok", data[:SECTOR]), "close ok"]


def check(args: argparse.Namespace, reference: argparse.Namespace, name: str,
          options: list[str], want: list[str], machine: tuple[str, ...] = ()) -> None:
    # Firmware reserves memory for the attached devices. Compare with the
    # same topology in a boot-only kernel, not with a bare-boot memory map.
    reference_lines = boot(reference, options, machine)
    try:
        reserved = memory_ranges(reference, reference_lines)
    except (ValueError, RuntimeError) as error:
        raise RuntimeError(f"{name} (reference): {error}\n" + "\n".join(reference_lines)) from error
    lines = boot(args, options, machine)
    try:
        spans = memory_ranges(args, lines)
        if args.arch == "x86_64":
            # The x86 loader reserves the linked image; EFI reserves its full window.
            reserved[1] = (symbols(args.nm, args.kernel)["__image_end"], reserved[1][1])
        if spans != reserved:
            raise RuntimeError("storage changed the usable RAM outside its reserved image")
        messages = [line.removeprefix(STORAGE) for line in lines if line.startswith(STORAGE)]
        if messages != want:
            mismatch = next((i for i, (actual, planned) in enumerate(zip(messages, want))
                             if actual != planned), min(len(messages), len(want)))
            raise RuntimeError(f"unexpected storage output at record {mismatch + 1}")
        if not (lines.index(PREFIX + "memory handoff OK") < lines.index(STORAGE + want[0]) <
                lines.index(PREFIX + "boot OK")):
            raise RuntimeError("storage did not run after the kernel validated the handoff")
    except (ValueError, RuntimeError) as error:
        summary = (line.rsplit(" ", 1)[0] if line.startswith(STORAGE + "read ") else line for line in lines)
        raise RuntimeError(f"{name}: {error}\n" + "\n".join(summary)) from error
    print(f"portable {args.arch} storage: {name}: PASS", flush=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arch", choices=("x86_64", "aarch64"))
    parser.add_argument("qemu")
    parser.add_argument("nm")
    parser.add_argument("disk_image")
    parser.add_argument("kernel")
    parser.add_argument("reference_disk")
    parser.add_argument("reference_kernel")
    parser.add_argument("--firmware", default="edk2-aarch64-code.fd")
    parser.add_argument("--loader", type=Path)
    args = parser.parse_args()
    args.fault = False
    if args.arch == "aarch64" and args.loader is None:
        parser.error("AArch64 storage requires the expected EFI loader")
    if any("," in path for path in (args.disk_image, args.reference_disk)):
        parser.error("boot image path cannot contain a comma")
    reference = argparse.Namespace(arch=args.arch, fault=args.fault, qemu=args.qemu, nm=args.nm,
                                   disk_image=args.reference_disk, kernel=args.reference_kernel,
                                   firmware=args.firmware)

    boot_image = Path(args.disk_image)
    reference_boot = Path(args.reference_disk)
    if args.arch == "aarch64":
        loader = args.loader.read_bytes()
        check_gpt_and_loader(boot_image, loader)
        check_gpt_and_loader(reference_boot, loader)
    original = image_hash(boot_image)
    reference_original = image_hash(reference_boot)
    check_reservations(args)
    with TemporaryDirectory(prefix="mini-os-storage-") as tmp:
        root = Path(tmp)
        images = {root / f"{tag}.img": data_image(tag) for tag in ("a", "b", "decoy")}
        for path, data in images.items():
            path.write_bytes(data)
        a, b, decoy = (root / f"{tag}.img" for tag in ("a", "b", "decoy"))
        error = root / "io-error.conf"
        error.write_text(f'[inject-error]\nevent = "read_aio"\nerrno = "{errno.EIO}"\nsector = "2"\n',
                         encoding="ascii")

        other = attach(decoy, "decoy", 6)
        cases = [
            ("data disk A with decoy", other + attach(a, "data", 5), expected(images[a])),
            ("data disk B with identical boot disk", other + attach(b, "data", 5), expected(images[b])),
            ("EIO after a completed block", attach(a, "data", 5, error=error), expected(images[a], True)),
            ("missing data slot with decoy present", other, ["open unavailable"]),
            ("legacy PCI function", attach(a, "data", 5, legacy=True), ["open unsupported"]),
            ("4096-byte logical block", attach(a, "data", 5, size=4096), ["open unsupported"]),
            ("writable backend", attach(a, "data", 5, readonly=False), ["open unsupported"]),
        ]
        for name, options, want in cases:
            check(args, reference, name, options, want)
        if args.arch == "aarch64":
            check(args, reference, "low ECAM and BAR window", attach(a, "data", 5), expected(images[a]),
                  ("highmem-ecam=off", "highmem-mmio=off"))
        if (image_hash(boot_image) != original or image_hash(reference_boot) != reference_original or
                any(path.read_bytes() != data for path, data in images.items())):
            raise RuntimeError("a storage run modified its boot or data image")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, RuntimeError, struct.error, subprocess.SubprocessError) as error:
        print(f"portable storage: {error}", file=sys.stderr)
        sys.exit(1)
