#ifndef MINI_OS_PORTABLE_DIYFS_H
#define MINI_OS_PORTABLE_DIYFS_H

#include "block.h"

enum diyfs_status {
    DIYFS_OK,
    DIYFS_INVALID_ARGUMENT,
    DIYFS_UNAVAILABLE,
    DIYFS_UNSUPPORTED,
    DIYFS_TRUNCATED,
    DIYFS_CORRUPT,
    DIYFS_DIRTY,
    DIYFS_IO_ERROR,
    DIYFS_TIMEOUT
};

struct diyfs_volume {
    const struct block_device *device;
    uint32_t root_first_block, root_block_count;
};

/* Mount the existing read-only layout at device LBA zero. The caller serializes
 * access and keeps the device, backend, geometry and contents stable while mounted.
 * The output must not alias device or its backend. Failure leaves no mounted
 * volume, including on remount. Success validates root metadata and its FAT
 * chain, not the entire disk. */
enum diyfs_status diyfs_mount(struct diyfs_volume *volume, const struct block_device *device);

#endif
