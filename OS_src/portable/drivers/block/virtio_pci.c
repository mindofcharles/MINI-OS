#include "virtio_pci.h"

enum {
    CFG_BYTES = 256,
    CFG_CAP_FIRST = 0x40,
    PCI_CAP_VENDOR = 9,
    VIRTIO_CAP_COMMON = 1,
    VIRTIO_CAP_NOTIFY = 2,
    VIRTIO_CAP_DEVICE = 4,
    MODERN_BAR = 4
};

static bool region_valid(struct virtio_pci_region region, uint32_t minimum)
{
    return region.offset % VIRTIO_PCI_PAGE_BYTES == 0 &&
           region.offset < VIRTIO_PCI_BAR_BYTES && region.bytes >= minimum &&
           region.bytes <= VIRTIO_PCI_PAGE_BYTES;
}

bool virtio_pci_layout_valid(const struct virtio_pci_layout *layout)
{
    return layout != NULL && layout->bar != 0 && layout->bar % VIRTIO_PCI_BAR_BYTES == 0 &&
           layout->bar <= UINT64_MAX - VIRTIO_PCI_BAR_BYTES &&
           region_valid(layout->common, 56) && region_valid(layout->device, 8) &&
           region_valid(layout->notify, 2) && layout->common.offset != layout->device.offset &&
           layout->common.offset != layout->notify.offset && layout->device.offset != layout->notify.offset;
}

enum block_status virtio_pci_discover(struct virtio_pci_layout *layout,
                                     uint32_t (*read32)(void *, unsigned int), void *context)
{
    if (layout == NULL) {
        return BLOCK_INVALID_ARGUMENT;
    }
    *layout = (struct virtio_pci_layout){0};
    if (read32 == NULL) {
        return BLOCK_INVALID_ARGUMENT;
    }
    const uint32_t id = read32(context, 0);
    if ((id & 0xffff) == 0xffff) {
        return BLOCK_UNAVAILABLE;
    }
    if (id != UINT32_C(0x10421af4) || (read32(context, 0x0c) & 0x007f0000) != 0 ||
        (read32(context, 0x04) & 0x00100000) == 0) {
        return BLOCK_UNSUPPORTED;
    }

    const uint32_t low = read32(context, 0x20);
    if ((low & 7) != 4) {  /* BAR4: 64-bit memory, with BAR5 as its high half. */
        return BLOCK_UNSUPPORTED;
    }
    struct virtio_pci_layout found = {
        .bar = ((uint64_t)read32(context, 0x24) << 32) | (low & ~UINT32_C(15))
    };

    uint64_t occupied = 0;
    unsigned int at = read32(context, 0x34) & 0xff;
    while (at != 0) {
        if (at < CFG_CAP_FIRST || at > CFG_BYTES - 4 || at % 4 != 0) {
            return BLOCK_UNSUPPORTED;
        }
        const unsigned int word = (at - CFG_CAP_FIRST) / 4;
        if ((occupied & (UINT64_C(1) << word)) != 0) {
            return BLOCK_UNSUPPORTED;
        }
        const uint32_t cap = read32(context, at);
        if ((cap & 0xff) == PCI_CAP_VENDOR) {
            const unsigned int bytes = (cap >> 16) & 0xff;
            const unsigned int type = cap >> 24;
            if (bytes < 16 || bytes > CFG_BYTES - at) {
                return BLOCK_UNSUPPORTED;
            }
            const uint64_t words = ((UINT64_C(1) << ((bytes + 3) / 4)) - 1) << word;
            if ((occupied & words) != 0) {
                return BLOCK_UNSUPPORTED;
            }
            occupied |= words;
            struct virtio_pci_region *region = NULL;
            if (type == VIRTIO_CAP_COMMON) {
                region = &found.common;
            } else if (type == VIRTIO_CAP_DEVICE) {
                region = &found.device;
            } else if (type == VIRTIO_CAP_NOTIFY) {
                if (bytes < 20) {
                    return BLOCK_UNSUPPORTED;
                }
                region = &found.notify;
                found.notify_multiplier = read32(context, at + 16);
            }
            if (region != NULL) {
                if (region->bytes != 0 || (read32(context, at + 4) & 0xff) != MODERN_BAR) {
                    return BLOCK_UNSUPPORTED;
                }
                region->offset = read32(context, at + 8);
                region->bytes = read32(context, at + 12);
                if (region->bytes == 0) {
                    return BLOCK_UNSUPPORTED;
                }
            }
        } else {
            occupied |= UINT64_C(1) << word;
        }
        at = (cap >> 8) & 0xff;
    }
    if (!virtio_pci_layout_valid(&found)) {
        return BLOCK_UNSUPPORTED;
    }
    *layout = found;
    return BLOCK_OK;
}
