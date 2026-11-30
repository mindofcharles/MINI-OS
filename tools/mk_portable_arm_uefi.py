#!/usr/bin/env python3
"""Build the fixed GPT/FAT32 boot image for the AArch64 UEFI loader."""

import argparse
import hashlib
from pathlib import Path
import struct
import uuid
import zlib

from portable_payload import AARCH64, kernel_payload


SECTOR = 512
DISK_SECTORS = 35 * 2048
ESP_START = 2048
ESP_SECTORS = 33 * 2048
ESP_TYPE = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
ENTRY_COUNT = 128
ENTRY_BYTES = 128
GPT_ENTRIES_SECTORS = ENTRY_COUNT * ENTRY_BYTES // SECTOR
RESERVED = 32
FAT_COUNT = 2
FAT_SECTORS = (ESP_SECTORS - RESERVED + 2 + (SECTOR // 4 + FAT_COUNT - 1)) // (SECTOR // 4 + FAT_COUNT)
DATA_START = RESERVED + FAT_COUNT * FAT_SECTORS
CLUSTERS = ESP_SECTORS - DATA_START
VOLUME = b"MINIOS ESP "
END_OF_CHAIN = 0x0fffffff
ROOT, EFI, BOOT, MINIOS = 2, 3, 4, 5


def application_valid(image: bytes) -> bool:
    if not 0x40 <= len(image) <= 1024 * 1024 or image[:2] != b"MZ":
        return False
    at = struct.unpack_from("<I", image, 0x3c)[0]
    if not 0x40 <= at <= len(image) - 24 or image[at:at + 6] != b"PE\0\0\x64\xaa":
        return False
    optional = struct.unpack_from("<H", image, at + 20)[0]
    return (70 <= optional <= len(image) - (at + 24)
            and struct.unpack_from("<H", image, at + 24)[0] == 0x20b
            and struct.unpack_from("<H", image, at + 24 + 68)[0] == 10)


def make_gpt(digest: str) -> list[tuple[int, bytes]]:
    disk_guid = uuid.uuid5(uuid.NAMESPACE_OID, "mini-os-uefi-disk:" + digest)
    esp_guid = uuid.uuid5(disk_guid, "esp")
    mbr = bytearray(SECTOR)
    struct.pack_into("<B3sB3sII", mbr, 446, 0, b"\0\x02\0", 0xee, b"\xff" * 3,
                     1, DISK_SECTORS - 1)
    mbr[510:] = b"\x55\xaa"
    entries = bytearray(ENTRY_COUNT * ENTRY_BYTES)
    struct.pack_into("<16s16sQQQ72s", entries, 0, ESP_TYPE.bytes_le, esp_guid.bytes_le,
                     ESP_START, ESP_START + ESP_SECTORS - 1, 0, "MINI-OS ESP".encode("utf-16-le"))
    checksum = zlib.crc32(entries)
    last = DISK_SECTORS - 1
    backup_entries = last - GPT_ENTRIES_SECTORS

    def header(here: int, other: int, region: int) -> bytes:
        sector = bytearray(SECTOR)
        struct.pack_into("<8sIIIIQQQQ16sQIII", sector, 0, b"EFI PART", 0x10000, 92, 0, 0,
                         here, other, 2 + GPT_ENTRIES_SECTORS, backup_entries - 1,
                         disk_guid.bytes_le, region, ENTRY_COUNT, ENTRY_BYTES, checksum)
        struct.pack_into("<I", sector, 16, zlib.crc32(sector[:92]))
        return bytes(sector)

    return [(0, bytes(mbr)), (1, header(1, last, 2)), (2, bytes(entries)),
            (backup_entries, bytes(entries)), (last, header(last, 1, backup_entries))]


def fat_boot_sector(serial: int) -> bytes:
    boot = bytearray(SECTOR)
    boot[:11] = b"\xeb\x58\x90MINIOS  "
    struct.pack_into("<HBHBHHBHHHII", boot, 11, SECTOR, 1, RESERVED, FAT_COUNT, 0, 0,
                     0xf8, 0, 63, 255, ESP_START, ESP_SECTORS)
    struct.pack_into("<IHHIHH", boot, 36, FAT_SECTORS, 0, 0, ROOT, 1, 6)
    struct.pack_into("<BBBI11s8s", boot, 64, 0x80, 0, 0x29, serial, VOLUME, b"FAT32   ")
    boot[90:92] = b"\xeb\xfe"  # Not a BIOS-bootable OS disk.
    boot[510:] = b"\x55\xaa"
    return bytes(boot)


def dir_entry(name: bytes, flags: int, cluster: int, length: int = 0) -> bytes:
    item = bytearray(32)
    struct.pack_into("<11sB", item, 0, name, flags)
    struct.pack_into("<HHH", item, 16, 0x21, 0x21, cluster >> 16)
    struct.pack_into("<HHI", item, 24, 0x21, cluster & 0xffff, length)
    return bytes(item)


def make_esp(loader: bytes | None, payload: bytes | None, serial: int) -> list[tuple[int, bytes]]:
    if not (65525 <= CLUSTERS <= FAT_SECTORS * SECTOR // 4 - 2):
        raise ValueError("invalid FAT32 geometry")
    fat = bytearray(FAT_SECTORS * SECTOR)
    struct.pack_into("<II4I", fat, 0, 0x0ffffff8, END_OF_CHAIN, *([END_OF_CHAIN] * 4))
    sections = []
    next_cluster = MINIOS + 1

    def file_entry(name: bytes, data: bytes | None) -> bytes:
        nonlocal next_cluster
        if data is None:
            return b""
        count = (len(data) + SECTOR - 1) // SECTOR
        if not 0 < count <= CLUSTERS + ROOT - next_cluster:
            raise ValueError("file does not fit EFI system partition")
        first = next_cluster
        for cluster in range(first, first + count):
            successor = END_OF_CHAIN if cluster + 1 == first + count else cluster + 1
            struct.pack_into("<I", fat, cluster * 4, successor)
        next_cluster += count
        sections.append((DATA_START + first - ROOT, data))
        return dir_entry(name, 0x20, first, len(data))

    def dots(cluster: int, parent: int) -> bytes:
        return dir_entry(b".          ", 0x10, cluster) + dir_entry(b"..         ", 0x10, parent)

    directories = (
        dir_entry(VOLUME, 0x08, 0) + dir_entry(b"EFI        ", 0x10, EFI),
        dots(EFI, 0) + dir_entry(b"BOOT       ", 0x10, BOOT) + dir_entry(b"MINIOS     ", 0x10, MINIOS),
        dots(BOOT, EFI) + file_entry(b"BOOTAA64EFI", loader),
        dots(MINIOS, EFI) + file_entry(b"KERNEL  BIN", payload),
    )
    for i, contents in enumerate(directories):
        sections.append((DATA_START + i, contents.ljust(SECTOR, b"\0")))

    boot = fat_boot_sector(serial)
    info = bytearray(SECTOR)
    free = CLUSTERS - (next_cluster - ROOT)
    struct.pack_into("<I", info, 0, 0x41615252)
    struct.pack_into("<III", info, 484, 0x61417272, free, next_cluster if free else 0xffffffff)
    struct.pack_into("<I", info, 508, 0xaa550000)
    sections += [(0, boot), (1, bytes(info)), (6, boot), (7, bytes(info))]
    sections += [(RESERVED + i * FAT_SECTORS, bytes(fat)) for i in range(FAT_COUNT)]
    return [(ESP_START + lba, data) for lba, data in sections]


def write_image(output: Path, loader: bytes | None, payload: bytes | None) -> None:
    # The test runner can omit either file to exercise source-selection failures.
    if loader is not None and not application_valid(loader):
        raise ValueError("expected an AArch64 PE32+ EFI application")
    digest = hashlib.sha256()
    for data in (loader, payload):
        digest.update(struct.pack("<Q", len(data) if data is not None else 0))
        if data is not None:
            digest.update(data)
    sections = make_gpt(digest.hexdigest()) + make_esp(loader, payload, int(digest.hexdigest()[:8], 16))
    with output.open("wb") as target:
        target.truncate(DISK_SECTORS * SECTOR)
        for lba, data in sections:
            target.seek(lba * SECTOR)
            target.write(data)


def arm_payload(elf: bytes, base: int, limit: int, maximum: int) -> bytes:
    # Both linked veneers are in the first two AArch64 instructions.
    flat = kernel_payload(elf, base, limit, maximum, AARCH64, entry_bytes=8)
    return struct.pack("<4sII", b"ARM1", len(flat), zlib.crc32(flat)) + flat


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("loader", type=Path)
    parser.add_argument("kernel", type=Path)
    parser.add_argument("output", type=Path)
    for name in ("base", "limit", "max-bytes"):
        parser.add_argument("--" + name, type=lambda value: int(value, 0), required=True)
    args = parser.parse_args()
    try:
        payload = arm_payload(args.kernel.read_bytes(), args.base, args.limit, args.max_bytes)
        write_image(args.output, args.loader.read_bytes(), payload)
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f"portable AArch64 UEFI disk: {error}\n")


if __name__ == "__main__":
    main()
