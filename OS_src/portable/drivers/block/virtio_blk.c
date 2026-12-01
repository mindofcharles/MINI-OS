#include "virtio_blk.h"

enum {
    DEVICE_FEATURE_SELECT = 0, DEVICE_FEATURE = 4,
    DRIVER_FEATURE_SELECT = 8, DRIVER_FEATURE = 12,
    NUM_QUEUES = 18, STATUS = 20, GENERATION = 21,
    QUEUE_SELECT = 22, QUEUE_SIZE = 24, QUEUE_ENABLE = 28, QUEUE_NOTIFY_OFF = 30,
    QUEUE_DESC = 32, QUEUE_DRIVER = 40, QUEUE_DEVICE = 48,
    STATUS_ACK = 1, STATUS_DRIVER = 2, STATUS_DRIVER_OK = 4,
    STATUS_FEATURES_OK = 8, STATUS_FAILED = 128,
    STATUS_NEGOTIATED = STATUS_ACK | STATUS_DRIVER | STATUS_FEATURES_OK,
    STATUS_RUNNING = STATUS_NEGOTIATED | STATUS_DRIVER_OK,
    FEATURE_LO_RO = 1 << 5, FEATURE_LO_BLK_SIZE = 1 << 6,
    FEATURE_HI_VERSION_1 = 1,
    CONFIG_BLK_SIZE = 20, CONFIG_TRIES = 8,
    DESC_NEXT = 1, DESC_WRITE = 2,
    AVAIL_NO_INTERRUPT = 1, USED_NO_NOTIFY = 1,
    BLK_IN = 0, BLK_S_OK = 0, BLK_S_IOERR = 1,
    BLK_S_UNWRITTEN = 0xff
};

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "virtqueue fields use native little endian");
_Static_assert(sizeof(struct virtio_blk_desc) == 16 && offsetof(struct virtio_blk_desc, length) == 8 &&
               offsetof(struct virtio_blk_desc, flags) == 12 && offsetof(struct virtio_blk_desc, next) == 14,
               "split descriptor layout");
_Static_assert(sizeof(struct virtio_blk_used_elem) == 8 && offsetof(struct virtio_blk_used_elem, length) == 4,
               "split used element layout");
_Static_assert(offsetof(struct virtio_blk_dma, descriptors) == 0 &&
               _Alignof(struct virtio_blk_dma) >= 16, "descriptor alignment");
_Static_assert(offsetof(struct virtio_blk_dma, avail) % 2 == 0 &&
               offsetof(struct virtio_blk_dma, avail.ring) == offsetof(struct virtio_blk_dma, avail) + 4,
               "available ring layout");
_Static_assert(offsetof(struct virtio_blk_dma, used) % 4 == 0 &&
               offsetof(struct virtio_blk_dma, used.ring) == offsetof(struct virtio_blk_dma, used) + 4,
               "used ring layout");
_Static_assert(sizeof(((struct virtio_blk_dma *)0)->request) == 16 &&
               offsetof(struct virtio_blk_dma, request.sector) ==
               offsetof(struct virtio_blk_dma, request) + 8, "block request layout");
_Static_assert(sizeof(struct virtio_blk_dma) <= 1024, "DMA arena budget");

static uint32_t common_read(const struct virtio_blk *blk, uint32_t offset, unsigned int width)
{
    return blk->io.read(blk->io.context, blk->common_offset + offset, width);
}

static void common_write(const struct virtio_blk *blk, uint32_t offset, unsigned int width, uint32_t value)
{
    blk->io.write(blk->io.context, blk->common_offset + offset, width, value);
}

static void write_address(const struct virtio_blk *blk, uint32_t offset, uint64_t address)
{
    common_write(blk, offset, 4, (uint32_t)address);
    common_write(blk, offset + 4, 4, (uint32_t)(address >> 32));
}

static enum block_status reset(struct virtio_blk *blk)
{
    blk->state = VIRTIO_BLK_QUARANTINED;
    if (!blk->io.bus_master(blk->io.context, false)) {
        return BLOCK_IO_ERROR;
    }
    common_write(blk, STATUS, 1, 0);
    for (unsigned int i = 0; i < blk->limits.reset_polls; ++i) {
        if (common_read(blk, STATUS, 1) == 0) {
            blk->io.barrier(blk->io.context);
            blk->state = VIRTIO_BLK_STOPPED;
            return BLOCK_OK;
        }
    }
    return BLOCK_TIMEOUT;
}

enum block_status virtio_blk_stop(struct virtio_blk *blk)
{
    if (blk->state == VIRTIO_BLK_READY) {
        return reset(blk);
    }
    return blk->state == VIRTIO_BLK_STOPPED ? BLOCK_OK : BLOCK_UNAVAILABLE;
}

static enum block_status init_failed(struct virtio_blk *blk, enum block_status reason)
{
    common_write(blk, STATUS, 1, common_read(blk, STATUS, 1) | STATUS_FAILED);
    const enum block_status stopped = reset(blk);
    return stopped == BLOCK_OK ? reason : stopped;
}

static enum block_status read_failed(struct virtio_blk *blk, enum block_status reason)
{
    /* Preserve the request error; an unconfirmed reset pins the arena. */
    (void)reset(blk);
    return reason;
}

static bool healthy(const struct virtio_blk *blk)
{
    return common_read(blk, STATUS, 1) == STATUS_RUNNING &&
           common_read(blk, GENERATION, 1) == blk->generation;
}

static enum block_status read_one(void *context, uint64_t lba, struct block_view *view)
{
    struct virtio_blk *blk = context;
    if (blk->state != VIRTIO_BLK_READY) {
        return BLOCK_UNAVAILABLE;
    }
    if (lba >= blk->device.block_count) {
        return BLOCK_OUT_OF_RANGE;
    }
    const uint16_t used = blk->next_used;
    const uint16_t next = (uint16_t)(used + 1);
    const unsigned int slot = used % VIRTIO_BLK_QUEUE_SIZE;
    if (!healthy(blk) || blk->dma.used.idx != used || blk->dma.avail.idx != used) {
        return read_failed(blk, BLOCK_IO_ERROR);
    }

    const uint64_t base = blk->dma_base;
    blk->dma.request.type = BLK_IN;
    blk->dma.request.reserved = 0;
    blk->dma.request.sector = lba;
    blk->dma.status = BLK_S_UNWRITTEN;
    blk->dma.descriptors[0] = (struct virtio_blk_desc){
        base + offsetof(struct virtio_blk_dma, request), sizeof(blk->dma.request), DESC_NEXT, 1
    };
    blk->dma.descriptors[1] = (struct virtio_blk_desc){
        base + offsetof(struct virtio_blk_dma, data), VIRTIO_BLK_SECTOR_BYTES, DESC_NEXT | DESC_WRITE, 2
    };
    blk->dma.descriptors[2] = (struct virtio_blk_desc){
        base + offsetof(struct virtio_blk_dma, status), 1, DESC_WRITE, 0
    };

    blk->dma.avail.ring[slot] = 0;
    blk->io.barrier(blk->io.context);
    blk->dma.avail.idx = next;
    blk->io.barrier(blk->io.context);
    if (!(blk->dma.used.flags & USED_NO_NOTIFY)) {
        blk->io.write(blk->io.context, blk->notify_offset, 2, 0);
    }

    for (unsigned int i = 0; i < blk->limits.completion_polls; ++i) {
        const uint16_t observed = blk->dma.used.idx;
        if (observed != used) {
            blk->io.barrier(blk->io.context);
            const uint32_t length = blk->dma.used.ring[slot].length;
            const uint8_t status = blk->dma.status;
            if (observed != next || blk->dma.used.ring[slot].id != 0 ||
                length == 0 || length > VIRTIO_BLK_SECTOR_BYTES + 1 || !healthy(blk)) {
                return read_failed(blk, BLOCK_IO_ERROR);
            }
            blk->next_used = next;
            if (status == BLK_S_IOERR) {
                return BLOCK_IO_ERROR;
            }
            if (status != BLK_S_OK || length != VIRTIO_BLK_SECTOR_BYTES + 1) {
                return read_failed(blk, BLOCK_IO_ERROR);
            }
            *view = (struct block_view){blk->dma.data, VIRTIO_BLK_SECTOR_BYTES};
            return BLOCK_OK;
        }
        if (i % 64 == 0 && !healthy(blk)) {
            return read_failed(blk, BLOCK_IO_ERROR);
        }
    }
    return read_failed(blk, BLOCK_TIMEOUT);
}

static enum block_status read_geometry(struct virtio_blk *blk, struct virtio_pci_region region,
                                       bool has_block_size, uint64_t *capacity)
{
    if (has_block_size && region.bytes < CONFIG_BLK_SIZE + 4) {
        return BLOCK_UNSUPPORTED;
    }
    for (unsigned int i = 0; i < CONFIG_TRIES; ++i) {
        const uint32_t generation = common_read(blk, GENERATION, 1);
        const uint32_t low = blk->io.read(blk->io.context, region.offset, 4);
        const uint32_t high = blk->io.read(blk->io.context, region.offset + 4, 4);
        const uint32_t size = has_block_size ?
            blk->io.read(blk->io.context, region.offset + CONFIG_BLK_SIZE, 4) : VIRTIO_BLK_SECTOR_BYTES;
        if (generation == common_read(blk, GENERATION, 1)) {
            *capacity = ((uint64_t)high << 32) | low;
            blk->generation = (uint8_t)generation;
            return size == VIRTIO_BLK_SECTOR_BYTES && *capacity != 0 ? BLOCK_OK : BLOCK_UNSUPPORTED;
        }
    }
    return BLOCK_IO_ERROR;
}

enum block_status virtio_blk_init(struct virtio_blk *blk, const struct virtio_pci_layout *layout,
                                  struct virtio_blk_io io, struct virtio_blk_limits limits)
{
    if (!blk || !layout || !io.read || !io.write || !io.bus_master || !io.dma_address ||
        !io.barrier || !limits.reset_polls || !limits.completion_polls) {
        return BLOCK_INVALID_ARGUMENT;
    }
    if (blk->state != VIRTIO_BLK_NEW) {
        return BLOCK_UNAVAILABLE;
    }
    if (!virtio_pci_layout_valid(layout)) {
        return BLOCK_UNSUPPORTED;
    }
    blk->io = io;
    blk->limits = limits;
    blk->common_offset = layout->common.offset;
    enum block_status result = reset(blk);
    if (result != BLOCK_OK) {
        return result;
    }

    common_write(blk, STATUS, 1, STATUS_ACK);
    common_write(blk, STATUS, 1, STATUS_ACK | STATUS_DRIVER);
    common_write(blk, DEVICE_FEATURE_SELECT, 4, 0);
    const uint32_t features = common_read(blk, DEVICE_FEATURE, 4);
    common_write(blk, DEVICE_FEATURE_SELECT, 4, 1);
    if (!(features & FEATURE_LO_RO) || !(common_read(blk, DEVICE_FEATURE, 4) & FEATURE_HI_VERSION_1)) {
        return init_failed(blk, BLOCK_UNSUPPORTED);
    }
    common_write(blk, DRIVER_FEATURE_SELECT, 4, 0);
    common_write(blk, DRIVER_FEATURE, 4, features & (FEATURE_LO_RO | FEATURE_LO_BLK_SIZE));
    common_write(blk, DRIVER_FEATURE_SELECT, 4, 1);
    common_write(blk, DRIVER_FEATURE, 4, FEATURE_HI_VERSION_1);
    common_write(blk, STATUS, 1, STATUS_NEGOTIATED);
    if (common_read(blk, STATUS, 1) != STATUS_NEGOTIATED) {
        return init_failed(blk, BLOCK_UNSUPPORTED);
    }

    uint64_t capacity;
    result = read_geometry(blk, layout->device, (features & FEATURE_LO_BLK_SIZE) != 0, &capacity);
    if (result != BLOCK_OK) {
        return init_failed(blk, result);
    }
    if (common_read(blk, NUM_QUEUES, 2) == 0) {
        return init_failed(blk, BLOCK_UNSUPPORTED);
    }
    common_write(blk, QUEUE_SELECT, 2, 0);
    if (common_read(blk, QUEUE_SIZE, 2) < VIRTIO_BLK_QUEUE_SIZE ||
        common_read(blk, QUEUE_ENABLE, 2) != 0) {
        return init_failed(blk, BLOCK_UNSUPPORTED);
    }
    const uint64_t doorbell = (uint64_t)common_read(blk, QUEUE_NOTIFY_OFF, 2) * layout->notify_multiplier;
    if (doorbell % 2 != 0 || doorbell > layout->notify.bytes - 2) {
        return init_failed(blk, BLOCK_UNSUPPORTED);
    }
    blk->notify_offset = layout->notify.offset + (uint32_t)doorbell;
    common_write(blk, QUEUE_SIZE, 2, VIRTIO_BLK_QUEUE_SIZE);
    if (common_read(blk, QUEUE_SIZE, 2) != VIRTIO_BLK_QUEUE_SIZE) {
        return init_failed(blk, BLOCK_IO_ERROR);
    }
    uint64_t base = 0;
    if (!io.dma_address(io.context, &blk->dma, sizeof(blk->dma), &base) || base == 0 ||
        base % _Alignof(struct virtio_blk_dma) != 0 || base > UINT64_MAX - sizeof(blk->dma)) {
        return init_failed(blk, BLOCK_UNSUPPORTED);
    }

    blk->dma_base = base;
    unsigned char *arena = (unsigned char *)&blk->dma;
    for (size_t i = 0; i < sizeof(blk->dma); ++i) {
        arena[i] = 0;
    }
    blk->dma.avail.flags = AVAIL_NO_INTERRUPT;
    write_address(blk, QUEUE_DESC, base + offsetof(struct virtio_blk_dma, descriptors));
    write_address(blk, QUEUE_DRIVER, base + offsetof(struct virtio_blk_dma, avail));
    write_address(blk, QUEUE_DEVICE, base + offsetof(struct virtio_blk_dma, used));
    io.barrier(io.context);
    common_write(blk, QUEUE_ENABLE, 2, 1);
    if (common_read(blk, QUEUE_ENABLE, 2) != 1 || !io.bus_master(io.context, true)) {
        return init_failed(blk, BLOCK_IO_ERROR);
    }
    common_write(blk, STATUS, 1, STATUS_RUNNING);
    if (!healthy(blk)) {
        return init_failed(blk, BLOCK_IO_ERROR);
    }

    blk->device = (struct block_device){VIRTIO_BLK_SECTOR_BYTES, capacity, blk, read_one};
    blk->state = VIRTIO_BLK_READY;
    return BLOCK_OK;
}
