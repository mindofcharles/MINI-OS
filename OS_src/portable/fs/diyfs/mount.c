#include "boot_endian.h"
#include "io.h"

static enum diyfs_status validate_root_chain(const struct block_device *device, uint32_t block,
                                             uint32_t count, struct diyfs_sector_cache *cache)
{
    for (uint32_t reserved = 0; reserved < DIYFS_FIRST_DATA_BLOCK; ++reserved) {
        uint16_t value;
        const enum diyfs_status status = diyfs_read_fat(device, reserved, cache, &value);
        if (status != DIYFS_OK) {
            return status;
        }
        if (value != DIYFS_FAT_EOC) {
            return DIYFS_CORRUPT;
        }
    }

    unsigned char visited[DIYFS_BLOCK_BITMAP_BYTES] = {0};
    for (uint32_t i = 0; i < count; ++i) {
        if (!diyfs_visit_block(visited, block)) {
            return DIYFS_CORRUPT;
        }
        uint16_t next;
        const enum diyfs_status status = diyfs_read_fat(device, block, cache, &next);
        if (status != DIYFS_OK) {
            return status;
        }
        block = next;
    }
    return block == DIYFS_FAT_EOC ? DIYFS_OK : DIYFS_CORRUPT;
}

enum diyfs_status diyfs_mount(struct diyfs_volume *volume, const struct block_device *device)
{
    if (!volume) {
        return DIYFS_INVALID_ARGUMENT;
    }
    *volume = (struct diyfs_volume){0};
    if (!device) {
        return DIYFS_INVALID_ARGUMENT;
    }
    if (!device->read_one) {
        return DIYFS_UNAVAILABLE;
    }
    if (device->block_size != DIYFS_SECTOR_BYTES) {
        return DIYFS_UNSUPPORTED;
    }
    if (device->block_count < DIYFS_VOLUME_SECTORS) {
        return DIYFS_TRUNCATED;
    }

    struct diyfs_sector_cache cache;
    cache.lba = UINT32_MAX;
    const unsigned char *sector = cache.bytes;
    enum diyfs_status status = diyfs_read_cached(device, FS_SUPERBLOCK_LBA, &cache);
    if (status != DIYFS_OK) {
        return status;
    }
    if (boot_le32(sector) != FS_MAGIC || boot_le32(sector + 4) != FS_INODE_COUNT ||
        boot_le32(sector + 8) != FS_DATA_BLOCK_COUNT || boot_le32(sector + 12) != FS_INODE_START_LBA ||
        boot_le32(sector + 16) != FS_DATA_START_LBA || boot_le32(sector + 20) != DIYFS_ROOT_INODE) {
        return DIYFS_CORRUPT;
    }
    if (boot_le32(sector + FS_SUPER_DIRTY_OFFSET) != 0) {
        return DIYFS_DIRTY;
    }

    status = diyfs_read_cached(device, FS_INODE_BMAP_LBA, &cache);
    if (status != DIYFS_OK) {
        return status;
    }
    if ((sector[0] & 1u) == 0) {
        return DIYFS_CORRUPT;
    }
    for (size_t i = DIYFS_INODE_BITMAP_BYTES; i < DIYFS_SECTOR_BYTES; ++i) {
        if (sector[i] != 0) {
            return DIYFS_CORRUPT;
        }
    }

    /* Root inode zero is the first record in the first inode sector. */
    status = diyfs_read_cached(device, FS_INODE_START_LBA, &cache);
    if (status != DIYFS_OK) {
        return status;
    }
    const uint32_t first = boot_le32(sector + DIYFS_INODE_FIRST_OFF);
    const uint32_t blocks = boot_le32(sector + DIYFS_INODE_BLOCKS_OFF);
    if (sector[DIYFS_INODE_TYPE_OFF] != DIYFS_DIRECTORY || sector[DIYFS_INODE_NAME_OFF] != '/' ||
        sector[DIYFS_INODE_NAME_OFF + 1] != 0 || boot_le32(sector + DIYFS_INODE_SIZE_OFF) != 0 ||
        boot_le32(sector + DIYFS_INODE_PARENT_OFF) != DIYFS_ROOT_INODE || !diyfs_data_block(first) ||
        blocks == 0 || blocks > DIYFS_USABLE_BLOCKS) {
        return DIYFS_CORRUPT;
    }

    status = validate_root_chain(device, first, blocks, &cache);
    if (status == DIYFS_OK) {
        *volume = (struct diyfs_volume){device, first, blocks};
    }
    return status;
}
