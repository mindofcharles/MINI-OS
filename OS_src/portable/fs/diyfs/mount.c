#include "boot_endian.h"
#include "diyfs.h"
#include "layout.h"

#include <stdbool.h>

static enum diyfs_status read_sector(const struct block_device *device, uint32_t lba,
                                     unsigned char sector[DIYFS_SECTOR_BYTES])
{
    switch (block_read(device, lba, 1, sector, DIYFS_SECTOR_BYTES)) {
    case BLOCK_OK: return DIYFS_OK;
    case BLOCK_UNAVAILABLE: return DIYFS_UNAVAILABLE;
    case BLOCK_UNSUPPORTED: return DIYFS_UNSUPPORTED;
    case BLOCK_TIMEOUT: return DIYFS_TIMEOUT;
    default: return DIYFS_IO_ERROR;
    }
}

static bool data_block(uint32_t block)
{
    return block >= DIYFS_FIRST_DATA_BLOCK && block < FS_DATA_BLOCK_COUNT;
}

static uint16_t fat_value(const unsigned char sector[DIYFS_SECTOR_BYTES], uint32_t block)
{
    const size_t off = (block % DIYFS_FAT_PER_SECTOR) * DIYFS_FAT_ENTRY_BYTES;
    return (uint16_t)((uint32_t)sector[off] | ((uint32_t)sector[off + 1] << 8));
}

static enum diyfs_status validate_root_chain(const struct block_device *device, uint32_t block,
                                             uint32_t count, unsigned char sector[DIYFS_SECTOR_BYTES])
{
    uint32_t cached_lba = FS_FAT_LBA;
    enum diyfs_status status = read_sector(device, cached_lba, sector);
    if (status != DIYFS_OK) {
        return status;
    }
    if (fat_value(sector, 0) != DIYFS_FAT_EOC || fat_value(sector, 1) != DIYFS_FAT_EOC) {
        return DIYFS_CORRUPT;
    }

    unsigned char visited[(FS_DATA_BLOCK_COUNT + 7) / 8] = {0};
    for (uint32_t i = 0; i < count; ++i) {
        if (!data_block(block)) {
            return DIYFS_CORRUPT;
        }
        const unsigned char bit = (unsigned char)(1u << (block % 8));
        if (visited[block / 8] & bit) {
            return DIYFS_CORRUPT;
        }
        visited[block / 8] |= bit;

        const uint32_t lba = FS_FAT_LBA + block / DIYFS_FAT_PER_SECTOR;
        if (lba != cached_lba) {
            status = read_sector(device, lba, sector);
            if (status != DIYFS_OK) {
                return status;
            }
            cached_lba = lba;
        }
        block = fat_value(sector, block);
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

    unsigned char sector[DIYFS_SECTOR_BYTES];
    enum diyfs_status status = read_sector(device, FS_SUPERBLOCK_LBA, sector);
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

    status = read_sector(device, FS_INODE_BMAP_LBA, sector);
    if (status != DIYFS_OK) {
        return status;
    }
    if ((sector[0] & 1u) == 0) {
        return DIYFS_CORRUPT;
    }
    for (size_t i = FS_INODE_COUNT / 8; i < sizeof(sector); ++i) {
        if (sector[i] != 0) {
            return DIYFS_CORRUPT;
        }
    }

    /* Root inode zero is the first record in the first inode sector. */
    status = read_sector(device, FS_INODE_START_LBA, sector);
    if (status != DIYFS_OK) {
        return status;
    }
    const uint32_t first = boot_le32(sector + DIYFS_INODE_FIRST_OFF);
    const uint32_t blocks = boot_le32(sector + DIYFS_INODE_BLOCKS_OFF);
    if (sector[DIYFS_INODE_TYPE_OFF] != DIYFS_DIRECTORY || sector[DIYFS_INODE_NAME_OFF] != '/' ||
        sector[DIYFS_INODE_NAME_OFF + 1] != 0 || boot_le32(sector + DIYFS_INODE_SIZE_OFF) != 0 ||
        boot_le32(sector + DIYFS_INODE_PARENT_OFF) != DIYFS_ROOT_INODE || !data_block(first) ||
        blocks == 0 || blocks > FS_DATA_BLOCK_COUNT - DIYFS_FIRST_DATA_BLOCK) {
        return DIYFS_CORRUPT;
    }

    status = validate_root_chain(device, first, blocks, sector);
    if (status == DIYFS_OK) {
        *volume = (struct diyfs_volume){device, first, blocks};
    }
    return status;
}
