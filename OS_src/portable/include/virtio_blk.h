#ifndef MINI_OS_PORTABLE_VIRTIO_BLK_H
#define MINI_OS_PORTABLE_VIRTIO_BLK_H

#include "virtio_pci.h"

enum { VIRTIO_BLK_SECTOR_BYTES = 512, VIRTIO_BLK_QUEUE_SIZE = 4 };

struct virtio_blk_io {
    void *context;
    uint32_t (*read)(void *, uint32_t offset, unsigned int width);
    void (*write)(void *, uint32_t offset, unsigned int width, uint32_t value);
    bool (*bus_master)(void *, bool on);
    /* Translate the whole, contiguous, coherent DMA arena. */
    bool (*dma_address)(void *, const void *, size_t, uint64_t *);
    /* Order both compiler and CPU accesses to DMA RAM and registers. */
    void (*barrier)(void *);
};

struct virtio_blk_limits {
    unsigned int reset_polls;
    unsigned int completion_polls;
};

struct virtio_blk_desc {
    uint64_t address;
    uint32_t length;
    uint16_t flags, next;
};

struct virtio_blk_used_elem {
    uint32_t id, length;
};

/* Native accesses use the little-endian CPU state of both kernel targets. */
struct virtio_blk_dma {
    _Alignas(16) struct virtio_blk_desc descriptors[VIRTIO_BLK_QUEUE_SIZE];
    struct {
        uint16_t flags;
        volatile uint16_t idx;
        uint16_t ring[VIRTIO_BLK_QUEUE_SIZE], used_event;
    } avail;
    struct {
        volatile uint16_t flags, idx;
        volatile struct virtio_blk_used_elem ring[VIRTIO_BLK_QUEUE_SIZE];
        uint16_t avail_event;
    } used;
    struct { uint32_t type, reserved; uint64_t sector; } request;
    unsigned char data[VIRTIO_BLK_SECTOR_BYTES];
    volatile uint8_t status;
};

enum virtio_blk_state {
    VIRTIO_BLK_NEW,
    VIRTIO_BLK_STOPPED,
    VIRTIO_BLK_READY,
    VIRTIO_BLK_QUARANTINED
};

struct virtio_blk {
    struct block_device device;
    struct virtio_blk_io io;
    struct virtio_blk_limits limits;
    struct virtio_blk_dma dma;
    uint64_t dma_base;
    uint32_t common_offset, notify_offset;
    uint16_t next_used;
    uint8_t generation;
    enum virtio_blk_state state;
};

/* One initialization per zeroed, durably reserved arena; methods are serialized.
 * Do not clear, move, or reclaim the arena if either reset cannot be confirmed. */
enum block_status virtio_blk_init(struct virtio_blk *blk, const struct virtio_pci_layout *layout,
                                  struct virtio_blk_io io, struct virtio_blk_limits limits);
enum block_status virtio_blk_stop(struct virtio_blk *blk);

#endif
