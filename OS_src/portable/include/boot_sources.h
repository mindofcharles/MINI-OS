#ifndef MINI_OS_PORTABLE_BOOT_SOURCES_H
#define MINI_OS_PORTABLE_BOOT_SOURCES_H

#include "boot.h"

/* The handoff starts empty and the source span must already be readable.
 * On failure the caller discards the handoff; partial input is never used. */
bool pc_e820_read(struct boot_info *info, const unsigned char *entries,
                  size_t bytes, unsigned int count);
bool virt_fdt_read(struct boot_info *info, const unsigned char *blob,
                   size_t accessible, uint64_t physical);

/* For an explicit handoff, the loader's map owns RAM discovery. Validate the
 * exact DTB extent and add only explicit firmware reservations. */
bool virt_fdt_reservations(struct boot_ranges *reserved, const unsigned char *blob, size_t bytes);

#endif
