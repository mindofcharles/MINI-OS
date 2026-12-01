#ifndef MINI_OS_PORTABLE_VIRTIO_PCI_H
#define MINI_OS_PORTABLE_VIRTIO_PCI_H

#include "block.h"

#include <stdbool.h>

enum {
    /* The pinned QEMU model has one 16 KiB modern memory BAR. */
    VIRTIO_PCI_BAR_BYTES = 16384,
    VIRTIO_PCI_PAGE_BYTES = 4096
};

struct virtio_pci_region {
    uint32_t offset;
    uint32_t bytes;
};

struct virtio_pci_layout {
    uint64_t bar;
    struct virtio_pci_region common;
    struct virtio_pci_region device;
    struct virtio_pci_region notify;
    uint32_t notify_multiplier;
};

/* Read conventional PCI configuration space of the selected function only.
 * No register writes, BAR sizing, or bus enumeration are performed. */
enum block_status virtio_pci_discover(struct virtio_pci_layout *layout,
                                     uint32_t (*read32)(void *, unsigned int), void *context);
bool virtio_pci_layout_valid(const struct virtio_pci_layout *layout);

#endif
