#ifndef MINI_OS_PORTABLE_AARCH64_BOOT_H
#define MINI_OS_PORTABLE_AARCH64_BOOT_H

/* Relative to the linked image start. The assembler checks the veneer offset. */
#define AARCH64_DISK_ENTRY_OFFSET 4

#ifndef __ASSEMBLER__
#include "boot.h"

enum {
    AARCH64_BOOT_PAGE_BYTES = 4096,
    AARCH64_BOOT_RANGE_LIMIT = 32,
    AARCH64_BOOT_DTB_MIN_BYTES = 40,
    AARCH64_BOOT_DTB_MAX_BYTES = 2 * 1024 * 1024,
    AARCH64_BOOT_VERSION = 1,
    AARCH64_BOOT_MAGIC = 0x46484241, /* ABHF */
    AARCH64_BOOT_MAGIC_OFF = 0,
    AARCH64_BOOT_VERSION_OFF = 4,
    AARCH64_BOOT_BYTES_OFF = 8,
    AARCH64_BOOT_FLAGS_OFF = 12,
    AARCH64_BOOT_DTB_ADDRESS_OFF = 16,
    AARCH64_BOOT_DTB_BYTES_OFF = 24,
    AARCH64_BOOT_LIST_BYTES = 8 + 16 * AARCH64_BOOT_RANGE_LIMIT,
    AARCH64_BOOT_RAM_OFF = 32,
    AARCH64_BOOT_RESERVED_OFF = AARCH64_BOOT_RAM_OFF + AARCH64_BOOT_LIST_BYTES,
    AARCH64_BOOT_LIVE_OFF = AARCH64_BOOT_RESERVED_OFF + AARCH64_BOOT_LIST_BYTES,
    AARCH64_BOOT_RECORD_BYTES = AARCH64_BOOT_LIVE_OFF + AARCH64_BOOT_LIST_BYTES
};

_Static_assert(AARCH64_BOOT_RECORD_BYTES == 1592 &&
               AARCH64_BOOT_RECORD_BYTES <= AARCH64_BOOT_PAGE_BYTES, "AArch64 boot record v1");
_Static_assert((int)BOOT_RANGE_CAPACITY >= (int)AARCH64_BOOT_RANGE_LIMIT,
               "internal ranges must hold any supported wire list");

/* The caller provides a readable full page at the verified physical address.
 * Outputs do not alias the input and are cleared on failure. */
bool aarch64_boot_record_read(struct boot_info *info, struct boot_range *dtb,
                              const unsigned char *page, size_t accessible, uint64_t physical);

/* Writes a full page only after validating the inputs; they do not alias the page. */
bool aarch64_boot_record_write(unsigned char *page, size_t accessible, uint64_t physical,
                               const struct boot_info *info, struct boot_range dtb);
#endif

#endif
