#!/usr/bin/env python3
"""Read a separate data disk after the portable PC BIOS disk boot."""

import argparse
import errno
from hashlib import sha256
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from portable_boot import PREFIX, capture, qemu_command, symbols, verify


STORAGE = "MINI_OS_STORAGE: "
SECTOR = 512
BLOCKS = 16
CANARY = b"\xa5" * SECTOR


def data_image(tag: str) -> bytes:
    return b"".join(sha256(f"portable-storage:{tag}:{lba}:{piece}".encode("ascii")).digest()
                    for lba in range(BLOCKS) for piece in range(SECTOR // 32))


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
    names = {"pc_storage_pd", "pc_storage_pt", "pc_storage_disk"}
    output = subprocess.run([args.nm, "--defined-only", "--print-size", args.kernel],
                            check=True, capture_output=True, text=True, timeout=8).stdout
    found = {}
    for line in output.splitlines():
        fields = line.split()
        if len(fields) == 4 and fields[-1] in names:
            address, size = (int(value, 16) for value in fields[:2])
            if not image["__image_start"] <= address < address + size <= image["__image_end"]:
                raise RuntimeError(f"{fields[-1]} is outside the reserved kernel image")
            if fields[-1] != "pc_storage_disk" and (size != 4096 or address % 4096):
                raise RuntimeError(f"{fields[-1]} is not exactly one aligned page")
            found[fields[-1]] = (address, address + size)
    spans = sorted(found.values())
    if found.keys() != names or any(a[1] > b[0] for a, b in zip(spans, spans[1:])):
        raise RuntimeError("missing or overlapping runtime page tables or DMA arena")


def reference_top(args: argparse.Namespace, options: list[str]) -> int:
    # SeaBIOS reserves additional RAM for each attached VirtIO disk, even
    # when booting the IDE disk. Use the regular kernel with the same devices.
    lines = capture(qemu_command(args) + options)
    ranges = [line for line in lines if line.startswith(PREFIX + "usable ")]
    if len(ranges) != 2:
        raise RuntimeError("unexpected reference memory ranges\n" + "\n".join(lines))
    top = int(ranges[1].rsplit(" ", 1)[1], 16)
    image = symbols(args.nm, args.kernel)
    if not image["__image_end"] < top <= 32 * 1024 * 1024 or top % 4096:
        raise RuntimeError("invalid top of usable RAM in the reference boot")
    verify(args, lines, spans=[(0x100000, image["__image_start"]), (image["__image_end"], top)])
    return top


def expected(data: bytes, error: bool = False) -> list[str]:
    def read(lba: int, count: int, status: str, payload: bytes) -> str:
        return f"read {lba:#018x} {count:#018x} {status} {payload.hex()}"

    multi = data[SECTOR:2 * SECTOR] + (CANARY if error else data[2 * SECTOR:3 * SECTOR])
    return ["open ok", f"blocks {BLOCKS:#018x}", read(0, 1, "ok", data[:SECTOR]),
            read(1, 2, "io-error" if error else "ok", multi),
            read(BLOCKS - 1, 1, "ok", data[-SECTOR:]), read(BLOCKS, 1, "range", CANARY),
            read(0, 1, "ok", data[:SECTOR]), "close ok"]


def check(args: argparse.Namespace, reference: argparse.Namespace, name: str,
          options: list[str], want: list[str]) -> None:
    top = reference_top(reference, options)
    lines = capture(qemu_command(args) + options)
    try:
        image = symbols(args.nm, args.kernel)
        verify(args, lines, spans=[(0x100000, image["__image_start"]), (image["__image_end"], top)])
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
    print(f"portable PC storage: {name}: PASS", flush=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu")
    parser.add_argument("nm")
    parser.add_argument("disk_image")
    parser.add_argument("kernel")
    parser.add_argument("reference_disk")
    parser.add_argument("reference_kernel")
    args = parser.parse_args()
    args.arch, args.fault = "x86_64", False
    if any("," in path for path in (args.disk_image, args.reference_disk)):
        parser.error("boot image path cannot contain a comma")
    reference = argparse.Namespace(arch=args.arch, fault=args.fault, qemu=args.qemu, nm=args.nm,
                                   disk_image=args.reference_disk, kernel=args.reference_kernel)

    boot = Path(args.disk_image)
    reference_boot = Path(args.reference_disk)
    original = boot.read_bytes()
    reference_original = reference_boot.read_bytes()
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
        if (boot.read_bytes() != original or reference_boot.read_bytes() != reference_original or
                any(path.read_bytes() != data for path, data in images.items())):
            raise RuntimeError("a storage run modified its boot or data image")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"portable storage: {error}", file=sys.stderr)
        sys.exit(1)
