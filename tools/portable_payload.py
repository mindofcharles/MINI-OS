"""Flatten the fixed-address ELF images used by the portable bootloaders."""

import struct


ELF_HEADER = struct.Struct("<16sHHIQQQIHHHHHH")
ELF_PROGRAM_HEADER = struct.Struct("<IIQQQQQQ")
X86_64 = 62
AARCH64 = 183


def kernel_payload(elf: bytes, base: int, limit: int, max_bytes: int,
                   machine: int, *, entry_bytes: int = 1) -> bytearray:
    if len(elf) < ELF_HEADER.size:
        raise ValueError("truncated ELF header")
    ident, kind, elf_machine, version, entry, phoff, _, _, ehsize, phsize, phnum, _, _, _ = (
        ELF_HEADER.unpack_from(elf)
    )
    if ident[:7] != b"\x7fELF\x02\x01\x01" or (kind, elf_machine, version) != (2, machine, 1):
        architecture = {X86_64: "x86-64", AARCH64: "AArch64"}[machine]
        raise ValueError(f"expected a little-endian {architecture} executable ELF")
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
            has_entry |= paddr == entry and filesz >= entry_bytes and bool(flags & 1)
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
