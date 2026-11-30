#ifndef MINI_OS_PORTABLE_BLOCK_H
#define MINI_OS_PORTABLE_BLOCK_H

#include <stddef.h>
#include <stdint.h>

enum block_status {
    BLOCK_OK,
    BLOCK_INVALID_ARGUMENT,
    BLOCK_OUT_OF_RANGE,
    BLOCK_UNAVAILABLE,
    BLOCK_UNSUPPORTED,
    BLOCK_IO_ERROR,
    BLOCK_TIMEOUT
};

struct block_view {
    const unsigned char *data;
    size_t bytes;
};

struct block_device {
    size_t block_size;
    uint64_t block_count;
    void *context;

    /* Read one valid LBA. On success the backend-owned view covers exactly one
     * complete block and remains valid until the next call on this device.
     * On error the view is ignored. A null callback means unavailable. */
    enum block_status (*read_one)(void *context, uint64_t lba, struct block_view *view);
};

/* Synchronous; serialize access to the device and keep its geometry stable.
 * dst must point to dst_bytes writable bytes disjoint from device-owned storage.
 * A null dev or dst, a zero count and an insufficient destination are invalid.
 * Zero geometry on an available device is unsupported. BLOCK_TIMEOUT can
 * represent exhaustion of a poll budget, not necessarily elapsed time.
 * Validation failures leave dst untouched. If a backend read fails, only a
 * verified prefix may have been copied; the full request did not succeed. */
enum block_status block_read(const struct block_device *dev, uint64_t first_lba,
                             uint64_t count, void *dst, size_t dst_bytes);

#endif
