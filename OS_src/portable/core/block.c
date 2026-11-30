#include "block.h"

enum block_status block_read(const struct block_device *dev, uint64_t first_lba,
                             uint64_t count, void *dst, size_t dst_bytes)
{
    if (!dev || !dst || count == 0) {
        return BLOCK_INVALID_ARGUMENT;
    }
    if (!dev->read_one) {
        return BLOCK_UNAVAILABLE;
    }
    const size_t block_size = dev->block_size;
    const uint64_t block_count = dev->block_count;
    if (block_size == 0 || block_count == 0) {
        return BLOCK_UNSUPPORTED;
    }
    if (first_lba >= block_count || count > block_count - first_lba) {
        return BLOCK_OUT_OF_RANGE;
    }
    /* Also rejects an unrepresentable byte count without multiplying. */
    if (count > dst_bytes / block_size) {
        return BLOCK_INVALID_ARGUMENT;
    }

    unsigned char *out = dst;
    for (uint64_t offset = 0; offset < count; ++offset) {
        struct block_view view = {0};
        const enum block_status status = dev->read_one(dev->context, first_lba + offset, &view);
        if (status != BLOCK_OK) {
            return status;
        }
        if (!view.data || view.bytes != block_size) {
            return BLOCK_IO_ERROR;
        }
        for (size_t i = 0; i < block_size; ++i) {
            out[i] = view.data[i];
        }
        out += block_size;
    }
    return BLOCK_OK;
}
