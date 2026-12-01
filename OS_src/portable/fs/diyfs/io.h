#ifndef MINI_OS_PORTABLE_DIYFS_IO_H
#define MINI_OS_PORTABLE_DIYFS_IO_H

#include "layout.h"

#include <stdbool.h>

struct diyfs_sector_cache {
    uint32_t lba;  /* Initialize to UINT32_MAX when empty. */
    unsigned char bytes[DIYFS_SECTOR_BYTES];
};

static inline enum diyfs_status diyfs_read_sector(const struct block_device *device, uint32_t lba,
                                                  unsigned char sector[DIYFS_SECTOR_BYTES])
{
    if (lba >= DIYFS_VOLUME_SECTORS) {
        return DIYFS_CORRUPT;
    }
    switch (block_read(device, lba, 1, sector, DIYFS_SECTOR_BYTES)) {
    case BLOCK_OK: return DIYFS_OK;
    case BLOCK_UNAVAILABLE: return DIYFS_UNAVAILABLE;
    case BLOCK_UNSUPPORTED: return DIYFS_UNSUPPORTED;
    case BLOCK_TIMEOUT: return DIYFS_TIMEOUT;
    default: return DIYFS_IO_ERROR;
    }
}

static inline enum diyfs_status diyfs_read_cached(const struct block_device *device, uint32_t lba,
                                                  struct diyfs_sector_cache *cache)
{
    if (lba < DIYFS_VOLUME_SECTORS && cache->lba == lba) {
        return DIYFS_OK;
    }
    const enum diyfs_status status = diyfs_read_sector(device, lba, cache->bytes);
    cache->lba = status == DIYFS_OK ? lba : UINT32_MAX;
    return status;
}

static inline bool diyfs_data_block(uint32_t block)
{
    return block >= DIYFS_FIRST_DATA_BLOCK && block < FS_DATA_BLOCK_COUNT;
}

static inline bool diyfs_visit_block(unsigned char visited[DIYFS_BLOCK_BITMAP_BYTES], uint32_t block)
{
    if (!diyfs_data_block(block)) {
        return false;
    }
    const unsigned char bit = (unsigned char)(1u << (block % 8));
    if (visited[block / 8] & bit) {
        return false;
    }
    visited[block / 8] |= bit;
    return true;
}

static inline enum diyfs_status diyfs_read_fat(const struct block_device *device, uint32_t block,
                                               struct diyfs_sector_cache *cache, uint16_t *value)
{
    if (block >= FS_DATA_BLOCK_COUNT) {
        return DIYFS_CORRUPT;
    }
    const uint32_t lba = FS_FAT_LBA + block / DIYFS_FAT_PER_SECTOR;
    const enum diyfs_status status = diyfs_read_cached(device, lba, cache);
    if (status == DIYFS_OK) {
        const size_t off = (block % DIYFS_FAT_PER_SECTOR) * DIYFS_FAT_ENTRY_BYTES;
        *value = (uint16_t)((uint32_t)cache->bytes[off] | ((uint32_t)cache->bytes[off + 1] << 8));
    }
    return status;
}

#endif
