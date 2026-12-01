#include "boot_endian.h"
#include "io.h"

static bool valid_name(const unsigned char *name, size_t bytes)
{
    if (bytes == 0 || bytes > DIYFS_NAME_MAX ||
        (name[0] == '.' && (bytes == 1 || (bytes == 2 && name[1] == '.')))) {
        return false;
    }
    for (size_t i = 0; i < bytes; ++i) {
        if (name[i] == 0 || name[i] == '/') {
            return false;
        }
    }
    return true;
}

static size_t disk_name_length(const unsigned char *name)
{
    size_t bytes = 0;
    while (bytes <= DIYFS_NAME_MAX && name[bytes] != 0) {
        ++bytes;
    }
    return bytes;
}

static bool inode_shape(const unsigned char *inode, enum diyfs_entry_type type, uint32_t size)
{
    const uint32_t first = boot_le32(inode + DIYFS_INODE_FIRST_OFF);
    const uint32_t blocks = boot_le32(inode + DIYFS_INODE_BLOCKS_OFF);
    if (blocks == 0) {
        return type == DIYFS_FILE && size == 0 && first == 0;
    }
    if (blocks > DIYFS_USABLE_BLOCKS || !diyfs_data_block(first)) {
        return false;
    }
    if (type == DIYFS_DIRECTORY) {
        return size == 0;
    }
    if (size == 0) {
        return blocks == 1;  /* A truncated empty file may retain one block. */
    }
    return blocks == size / DIYFS_SECTOR_BYTES + (size % DIYFS_SECTOR_BYTES != 0);
}

static enum diyfs_status visit_slot(const struct block_device *device, const unsigned char *slot,
                                    struct diyfs_sector_cache *cache,
                                    unsigned char unseen[DIYFS_INODE_BITMAP_BYTES],
                                    diyfs_dir_visitor visit, void *context)
{
    const uint32_t number = boot_le32(slot + DIYFS_DIRENT_INODE_OFF);
    if (number == DIYFS_ROOT_INODE) {
        /* An empty slot is completely zero, not a directory terminator. */
        for (size_t i = 0; i < DIYFS_DIRENT_BYTES; ++i) {
            if (slot[i] != 0) {
                return DIYFS_CORRUPT;
            }
        }
        return DIYFS_OK;
    }

    const uint8_t type = slot[DIYFS_DIRENT_TYPE_OFF];
    if (number >= FS_INODE_COUNT || (type != DIYFS_FILE && type != DIYFS_DIRECTORY)) {
        return DIYFS_CORRUPT;
    }
    const unsigned char bit = (unsigned char)(1u << (number % 8));
    if (!(unseen[number / 8] & bit)) {
        return DIYFS_CORRUPT;  /* Unallocated inode or a second reference. */
    }

    const unsigned char *name = slot + DIYFS_DIRENT_NAME_OFF;
    const size_t bytes = disk_name_length(name);
    if (!valid_name(name, bytes)) {
        return DIYFS_CORRUPT;
    }
    const uint32_t lba = FS_INODE_START_LBA + number / DIYFS_INODES_PER_SECTOR;
    const enum diyfs_status status = diyfs_read_cached(device, lba, cache);
    if (status != DIYFS_OK) {
        return status;
    }
    const unsigned char *inode = cache->bytes + (number % DIYFS_INODES_PER_SECTOR) * DIYFS_INODE_BYTES;
    const uint32_t size = boot_le32(inode + DIYFS_INODE_SIZE_OFF);
    const enum diyfs_entry_type kind = (enum diyfs_entry_type)type;
    if (inode[DIYFS_INODE_TYPE_OFF] != type || boot_le32(inode + DIYFS_INODE_PARENT_OFF) != DIYFS_ROOT_INODE ||
        !inode_shape(inode, kind, size)) {
        return DIYFS_CORRUPT;
    }
    /* The directory and inode store the same name, including its NUL.
     * Case folding is only for lookup, not for validating the mirror. */
    for (size_t i = 0; i <= bytes; ++i) {
        if (inode[DIYFS_INODE_NAME_OFF + i] != name[i]) {
            return DIYFS_CORRUPT;
        }
    }

    struct diyfs_dir_entry entry = {.inode = number, .size = size, .type = kind};
    for (size_t i = 0; i < bytes; ++i) {
        entry.name[i] = (char)name[i];
    }
    unseen[number / 8] &= (unsigned char)~bit;
    return visit(context, &entry);
}

enum diyfs_status diyfs_root_foreach(const struct diyfs_volume *volume, diyfs_dir_visitor visit, void *context)
{
    if (!volume || !volume->device || !visit) {
        return DIYFS_INVALID_ARGUMENT;
    }
    uint32_t block = volume->root_first_block;
    const uint32_t count = volume->root_block_count;
    if (!diyfs_data_block(block) || count == 0 || count > DIYFS_USABLE_BLOCKS) {
        return DIYFS_CORRUPT;
    }

    const struct block_device *device = volume->device;
    struct diyfs_sector_cache cache;
    cache.lba = UINT32_MAX;
    enum diyfs_status status = diyfs_read_cached(device, FS_INODE_BMAP_LBA, &cache);
    if (status != DIYFS_OK) {
        return status;
    }
    unsigned char unseen[DIYFS_INODE_BITMAP_BYTES];
    for (size_t i = 0; i < sizeof(unseen); ++i) {
        unseen[i] = cache.bytes[i];
    }

    unsigned char visited[DIYFS_BLOCK_BITMAP_BYTES] = {0};
    unsigned char sector[DIYFS_SECTOR_BYTES];
    for (uint32_t i = 0; i < count; ++i) {
        if (!diyfs_visit_block(visited, block)) {
            return DIYFS_CORRUPT;
        }
        uint16_t next;
        status = diyfs_read_fat(device, block, &cache, &next);
        if (status != DIYFS_OK) {
            return status;
        }
        const bool last = i + 1 == count;
        if (last ? next != DIYFS_FAT_EOC : !diyfs_data_block(next)) {
            return DIYFS_CORRUPT;
        }
        status = diyfs_read_sector(device, FS_DATA_START_LBA + block, sector);
        if (status != DIYFS_OK) {
            return status;
        }
        for (size_t off = 0; off < sizeof(sector); off += DIYFS_DIRENT_BYTES) {
            status = visit_slot(device, sector + off, &cache, unseen, visit, context);
            if (status != DIYFS_OK) {
                return status;
            }
        }
        block = next;
    }
    return DIYFS_OK;
}

struct root_match {
    const unsigned char *name;
    size_t bytes;
    struct diyfs_dir_entry entry;
    bool found;
};

static unsigned char ascii_fold(unsigned char value)
{
    return value >= 'A' && value <= 'Z' ? (unsigned char)(value + ('a' - 'A')) : value;
}

static enum diyfs_status match_entry(void *context, const struct diyfs_dir_entry *entry)
{
    struct root_match *match = context;
    for (size_t i = 0; i < match->bytes; ++i) {
        if (ascii_fold((unsigned char)entry->name[i]) != ascii_fold(match->name[i])) {
            return DIYFS_OK;
        }
    }
    if (entry->name[match->bytes] != '\0') {
        return DIYFS_OK;
    }
    if (match->found) {
        return DIYFS_CORRUPT;
    }
    match->entry = *entry;
    match->found = true;
    return DIYFS_OK;
}

enum diyfs_status diyfs_root_lookup(const struct diyfs_volume *volume, const char *name, size_t name_bytes,
                                    struct diyfs_dir_entry *out)
{
    if (!out) {
        return DIYFS_INVALID_ARGUMENT;
    }
    *out = (struct diyfs_dir_entry){0};
    if (!name || !valid_name((const unsigned char *)name, name_bytes)) {
        return DIYFS_INVALID_ARGUMENT;
    }

    struct root_match match = {.name = (const unsigned char *)name, .bytes = name_bytes};
    const enum diyfs_status status = diyfs_root_foreach(volume, match_entry, &match);
    if (status != DIYFS_OK) {
        return status;
    }
    if (!match.found) {
        return DIYFS_NOT_FOUND;
    }
    *out = match.entry;
    return DIYFS_OK;
}
