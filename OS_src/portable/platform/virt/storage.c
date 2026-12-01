#include "aarch64_boot.h"
#include "layout.h"
#include "pci.h"
#include "storage.h"
#include "virtio_blk.h"

enum {
    PCI_COMMAND = 4, PCI_MEMORY = 2, PCI_MASTER = 4, PCI_NO_INTX = 1 << 10,
    DATA_SLOT = 5, ECAM_DEVICE_SHIFT = 15
};

struct virt_storage_context {
    struct boot_range dtb;
    const struct boot_info *memory;
    uintptr_t function, bar;
};

static struct virt_storage_context storage;
static struct virtio_blk virt_storage_disk;

void virt_storage_set_dtb(struct boot_range dtb)
{
    storage.dtb = dtb;
}

static bool live_contains(const struct boot_info *info, struct boot_range span)
{
    if (span.begin >= span.end) {
        return false;
    }
    for (size_t i = 0; i < info->live.count; ++i) {
        if (info->live.items[i].begin <= span.begin && span.end <= info->live.items[i].end) {
            return true;
        }
    }
    return false;
}

static bool touches_ram(const struct boot_info *info, struct boot_range span)
{
    for (size_t i = 0; i < info->ram.count; ++i) {
        if (span.begin < info->ram.items[i].end && info->ram.items[i].begin < span.end) {
            return true;
        }
    }
    return false;
}

static uint32_t config_read32(void *context, unsigned int offset)
{
    const struct virt_storage_context *virt = context;
    return *(const volatile uint32_t *)(virt->function + offset);
}

static bool bus_master(void *context, bool enabled)
{
    const struct virt_storage_context *virt = context;
    volatile uint16_t *command = (volatile uint16_t *)(virt->function + PCI_COMMAND);
    const uint16_t mask = PCI_MEMORY | PCI_MASTER | PCI_NO_INTX;
    const uint16_t bits = PCI_MEMORY | PCI_NO_INTX | (enabled ? PCI_MASTER : 0);
    /* Keep the adjacent W1C status half untouched. */
    *command = (uint16_t)((*command & ~mask) | bits);
    return (*command & mask) == bits;
}

static uint32_t bar_read(void *context, uint32_t offset, unsigned int width)
{
    const struct virt_storage_context *virt = context;
    const uintptr_t address = virt->bar + offset;
    if (width == 1) {
        return *(const volatile uint8_t *)address;
    }
    if (width == 2) {
        return *(const volatile uint16_t *)address;
    }
    return *(const volatile uint32_t *)address;
}

static void bar_write(void *context, uint32_t offset, unsigned int width, uint32_t value)
{
    const struct virt_storage_context *virt = context;
    const uintptr_t address = virt->bar + offset;
    if (width == 1) {
        *(volatile uint8_t *)address = (uint8_t)value;
    } else if (width == 2) {
        *(volatile uint16_t *)address = (uint16_t)value;
    } else {
        *(volatile uint32_t *)address = value;
    }
}

static bool dma_address(void *context, const void *ptr, size_t bytes, uint64_t *address)
{
    const struct virt_storage_context *virt = context;
    const uintptr_t begin = (uintptr_t)ptr;
    if (ptr != &virt_storage_disk.dma || bytes != sizeof(virt_storage_disk.dma) ||
        begin < VIRT_RAM_BASE || begin < (uintptr_t)__image_start || begin >= VIRT_UEFI_RAM_END ||
        bytes > VIRT_UEFI_RAM_END - begin || begin + bytes > (uintptr_t)__image_end ||
        !live_contains(virt->memory, (struct boot_range){begin, begin + bytes})) {
        return false;
    }
    /* MMU and caches are off; the pinned coherent PCI host has identity DMA. */
    *address = begin;
    return true;
}

static void barrier(void *context)
{
    (void)context;
    __asm__ volatile("dmb sy" ::: "memory");
}

enum block_status platform_storage_open(const struct boot_info *info, const struct block_device **dev)
{
    *dev = NULL;
    const struct boot_range dtb = storage.dtb;
    if (storage.bar != 0 || dtb.begin == 0) {
        return BLOCK_UNAVAILABLE;
    }
    if (dtb.begin < VIRT_RAM_BASE || dtb.end > VIRT_BOOT_READ_END || !live_contains(info, dtb)) {
        return BLOCK_UNSUPPORTED;
    }

    struct virt_pci_host host;
    enum block_status status = virt_fdt_pci(&host, (const unsigned char *)(uintptr_t)dtb.begin,
                                           (size_t)(dtb.end - dtb.begin));
    if (status != BLOCK_OK) {
        return status;
    }
    /* No PCI enumeration: only segment 0, bus 0, device 5, function 0. */
    const uint64_t offset = (uint64_t)DATA_SLOT << ECAM_DEVICE_SHIFT;
    if (host.ecam.end - host.ecam.begin < offset + VIRT_PCI_FUNCTION_BYTES || touches_ram(info, host.ecam)) {
        return BLOCK_UNSUPPORTED;
    }
    storage.function = (uintptr_t)(host.ecam.begin + offset);
    struct virtio_pci_layout layout;
    status = virtio_pci_discover(&layout, config_read32, &storage);
    if (status != BLOCK_OK) {
        return status;
    }
    struct boot_range bar;
    if (!virt_pci_translate_bar(&host, layout.bar, VIRTIO_PCI_BAR_BYTES, &bar) || touches_ram(info, bar)) {
        return BLOCK_UNSUPPORTED;
    }
    storage.memory = info;
    storage.bar = (uintptr_t)bar.begin;
    const struct virtio_blk_io io = {&storage, bar_read, bar_write, bus_master, dma_address, barrier};
    status = virtio_blk_init(&virt_storage_disk, &layout, io, (struct virtio_blk_limits){4096, 30000000});
    if (status == BLOCK_OK) {
        *dev = &virt_storage_disk.device;
    }
    return status;
}

enum block_status platform_storage_close(void)
{
    return virtio_blk_stop(&virt_storage_disk);
}
