#ifndef MINI_OS_PORTABLE_VIRT_LAYOUT_H
#define MINI_OS_PORTABLE_VIRT_LAYOUT_H

/* Shared by the two pinned virt boot profiles, not a board discovery API. */
enum {
    VIRT_RAM_BASE = 0x40000000,
    VIRT_BOOT_READ_END = 0x42000000,
    VIRT_UEFI_RAM_END = 0x48000000,
    VIRT_PL011_BASE = 0x09000000
};

#endif
