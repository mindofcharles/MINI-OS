#ifndef MINI_OS_PORTABLE_VIRT_PCI_H
#define MINI_OS_PORTABLE_VIRT_PCI_H

#include "block.h"
#include "boot.h"

enum { VIRT_PCI_MEMORY_WINDOWS = 2, VIRT_PCI_FUNCTION_BYTES = 4096 };

struct virt_pci_window {
    struct boot_range bus;
    struct boot_range cpu;
};

struct virt_pci_host {
    struct boot_range ecam;
    size_t count;
    struct virt_pci_window memory[VIRT_PCI_MEMORY_WINDOWS];
};

/* The input DTB is already physically readable. Only the pinned virt root
 * complex is supported. No RAM ownership is inferred from this description. */
enum block_status virt_fdt_pci(struct virt_pci_host *host, const unsigned char *blob, size_t bytes);
bool virt_pci_translate_bar(const struct virt_pci_host *host, uint64_t bus, size_t bytes,
                            struct boot_range *cpu);

/* The disk entry publishes the already validated, still-reserved DTB. */
void virt_storage_set_dtb(struct boot_range dtb);

#endif
