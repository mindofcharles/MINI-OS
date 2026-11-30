#ifndef MINI_OS_PORTABLE_EFI_MEMORY_H
#define MINI_OS_PORTABLE_EFI_MEMORY_H

#include "boot.h"

enum {
    EFI_MAP_PAGE_BYTES = 4096,
    EFI_MAP_DESCRIPTOR_VERSION = 1,
    EFI_MAP_DESCRIPTOR_BYTES = 40,
    EFI_MAP_DESCRIPTOR_LIMIT = 256,
    EFI_MAP_BYTE_LIMIT = 16 * 1024
};

/* Convert the map accepted at firmware exit. Live intervals are a canonical
 * list of loader-owned, page-aligned allocations. The inputs are readable and
 * do not alias info. Failure leaves no handoff. */
bool efi_memory_read(struct boot_info *info, const unsigned char *map, size_t bytes,
                     size_t stride, uint32_t version, const struct boot_ranges *live);

/* Before exiting firmware services, prove a source DTB span is readable RAM
 * in one BootServicesData or ACPIReclaimMemory descriptor of a valid map. */
bool efi_memory_dtb_backed(const unsigned char *map, size_t bytes, size_t stride,
                           uint32_t version, uint64_t address, uint64_t length);

#endif
