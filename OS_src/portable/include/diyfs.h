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
    DIYFS_TIMEOUT,
    DIYFS_NOT_FOUND
};

struct diyfs_volume {
    const struct block_device *device;
    uint32_t root_first_block, root_block_count;
};

enum { DIYFS_NAME_MAX = 26 };

enum diyfs_entry_type { DIYFS_FILE = 1, DIYFS_DIRECTORY = 2 };

struct diyfs_dir_entry {
    uint32_t inode, size;
    enum diyfs_entry_type type;
    char name[DIYFS_NAME_MAX + 1];
};

typedef enum diyfs_status (*diyfs_dir_visitor)(void *context, const struct diyfs_dir_entry *entry);

/* Mount the existing read-only layout at device LBA zero. The caller serializes
 * access and keeps the device, backend, geometry and contents stable while mounted.
 * The output must not alias device or its backend. Failure leaves no mounted
 * volume, including on remount. Success validates root metadata and its FAT
 * chain, not the entire disk. */
enum diyfs_status diyfs_mount(struct diyfs_volume *volume, const struct block_device *device);

/* Visit validated root entries in disk order. The entry is borrowed for the
 * call only. The visitor must not reenter this device; a non-OK status stops
 * the walk. An error may follow a visited prefix. This does not audit name
 * uniqueness or child block chains; use a successfully mounted volume. */
enum diyfs_status diyfs_root_foreach(const struct diyfs_volume *volume, diyfs_dir_visitor visit, void *context);

/* Match one root name with ASCII case folding. The name span excludes NUL.
 * out must not alias the name, volume, device or backend. Publish only after a
 * complete scan with one match. On failure (including not found) clear out.
 * Use a successfully mounted volume under the same lifetime rules as mount. */
enum diyfs_status diyfs_root_lookup(const struct diyfs_volume *volume, const char *name, size_t name_bytes,
                                    struct diyfs_dir_entry *out);

#endif
