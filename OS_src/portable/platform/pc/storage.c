#include "boot.h"
#include "storage.h"
#include "virtio_blk.h"

#define PC_CONST(name, value) enum { name = value };
#include "layout.def"
#undef PC_CONST

enum {
    CFG_SELECT = 0xcf8, CFG_DATA = 0xcfc,
    PCI_COMMAND = 4, PCI_MEMORY = 2, PCI_MASTER = 4, PCI_NO_INTX = 1 << 10,
    DATA_SLOT = 5,
    PAGE_BYTES = 4096, PAGE_ENTRIES = 512,
    PC_BOOT_MAP_BYTES = 0x400000,
    PC_PDPT = PC_PML4 + PAGE_BYTES,
    MAP_WRITE = 3, MAP_WRITE_UC = MAP_WRITE | 0x18,
    PAT_MSR = 0x277, PAT_UC_SLOT_SHIFT = 24
};

/* Pinned SeaBIOS i440fx aperture. It shares one PT and does not include RAM,
 * the APICs, or the firmware window. Reject other BAR placements. */
static const uint64_t aperture_begin = UINT64_C(0xfe000000);
static const uint64_t aperture_end = UINT64_C(0xfe200000);

struct pc_storage_context {
    const struct boot_info *memory;
    uintptr_t bar;
};

static struct pc_storage_context storage;
static struct virtio_blk pc_storage_disk;
static _Alignas(PAGE_BYTES) volatile uint64_t pc_storage_pd[PAGE_ENTRIES];
static _Alignas(PAGE_BYTES) volatile uint64_t pc_storage_pt[PAGE_ENTRIES];

_Static_assert(sizeof(pc_storage_pd) == PAGE_BYTES && sizeof(pc_storage_pt) == PAGE_BYTES,
               "one page per runtime table");

static void cfg_select(unsigned int offset)
{
    const uint32_t address = UINT32_C(0x80000000) | (DATA_SLOT << 11) | offset;
    __asm__ volatile("outl %0, %w1" :: "a"(address), "Nd"((uint16_t)CFG_SELECT) : "memory");
}

static uint32_t config_read32(void *context, unsigned int offset)
{
    (void)context;
    uint32_t value;
    cfg_select(offset);
    __asm__ volatile("inl %w1, %0" : "=a"(value) : "Nd"((uint16_t)CFG_DATA) : "memory");
    return value;
}

static bool bus_master(void *context, bool enabled)
{
    const uint16_t mask = PCI_MEMORY | PCI_MASTER | PCI_NO_INTX;
    const uint16_t bits = PCI_MEMORY | PCI_NO_INTX | (enabled ? PCI_MASTER : 0);
    const uint16_t command = (uint16_t)((config_read32(context, PCI_COMMAND) & ~mask) | bits);
    cfg_select(PCI_COMMAND);
    /* Do not write the adjacent W1C status register. */
    __asm__ volatile("outw %w0, %w1" :: "a"(command), "Nd"((uint16_t)CFG_DATA) : "memory");
    return (config_read32(context, PCI_COMMAND) & mask) == bits;
}

static uint32_t bar_read(void *context, uint32_t offset, unsigned int width)
{
    const struct pc_storage_context *pc = context;
    const uintptr_t address = pc->bar + offset;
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
    const struct pc_storage_context *pc = context;
    const uintptr_t address = pc->bar + offset;
    if (width == 1) {
        *(volatile uint8_t *)address = (uint8_t)value;
    } else if (width == 2) {
        *(volatile uint16_t *)address = (uint16_t)value;
    } else {
        *(volatile uint32_t *)address = value;
    }
}

static void barrier(void *context)
{
    (void)context;
    __asm__ volatile("mfence" ::: "memory");
}

static bool in_live_image(const struct boot_info *info, uint64_t begin, size_t bytes)
{
    if (begin < (uintptr_t)__image_start || begin >= PC_BOOT_MAP_BYTES || bytes == 0 ||
        bytes > PC_BOOT_MAP_BYTES - begin || begin + bytes > (uintptr_t)__image_end) {
        return false;
    }
    for (size_t i = 0; i < info->live.count; ++i) {
        if (info->live.items[i].begin <= begin && begin + bytes <= info->live.items[i].end) {
            return true;
        }
    }
    return false;
}

static bool dma_address(void *context, const void *ptr, size_t bytes, uint64_t *address)
{
    const struct pc_storage_context *pc = context;
    const uintptr_t begin = (uintptr_t)ptr;
    if (ptr != &pc_storage_disk.dma || bytes != sizeof(pc_storage_disk.dma) ||
        !in_live_image(pc->memory, begin, bytes)) {
        return false;
    }
    *address = begin;  /* Coherent, identity DMA on this no-IOMMU QEMU profile. */
    return true;
}

static bool uncached_pat_slot(void)
{
    uint32_t leaf = 1;
    uint32_t edx;
    __asm__ volatile("cpuid" : "+a"(leaf), "=d"(edx) :: "ebx", "ecx", "memory");
    const uint32_t required = (1u << 5) | (1u << 16) | (1u << 26);  /* MSR, PAT, SSE2. */
    if ((edx & required) != required) {
        return false;
    }
    uint32_t low;
    __asm__ volatile("rdmsr" : "=a"(low) : "c"((uint32_t)PAT_MSR) : "edx", "memory");
    /* In a 4 KiB PTE, PAT=0 and PCD=PWT=1 select PAT entry 3. */
    return (low >> PAT_UC_SLOT_SHIFT) == 0;
}

static bool map_registers(const struct boot_info *info, const struct virtio_pci_layout *layout)
{
    const uint64_t base = layout->bar;
    if (base < aperture_begin || base >= aperture_end || VIRTIO_PCI_BAR_BYTES > aperture_end - base ||
        !in_live_image(info, (uintptr_t)pc_storage_pd, sizeof(pc_storage_pd)) ||
        !in_live_image(info, (uintptr_t)pc_storage_pt, sizeof(pc_storage_pt)) || !uncached_pat_slot()) {
        return false;
    }
    for (size_t i = 0; i < info->ram.count; ++i) {
        if (base < info->ram.items[i].end && info->ram.items[i].begin < base + VIRTIO_PCI_BAR_BYTES) {
            return false;
        }
    }

    uintptr_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3) :: "memory");
    const volatile uint64_t *pml4 = (const volatile uint64_t *)(uintptr_t)PC_PML4;
    volatile uint64_t *pdpt = (volatile uint64_t *)(uintptr_t)PC_PDPT;
    const size_t pdpt_index = (size_t)(base >> 30);
    if (cr3 != PC_PML4 || (pml4[0] & ~UINT64_C(0x20)) != (PC_PDPT | MAP_WRITE) ||
        pdpt[pdpt_index] != 0) {
        return false;
    }

    const uint32_t offsets[] = {layout->common.offset, layout->device.offset, layout->notify.offset};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        const uint64_t page = base + offsets[i];
        pc_storage_pt[(page >> 12) & (PAGE_ENTRIES - 1)] = page | MAP_WRITE_UC;
    }
    pc_storage_pd[(base >> 21) & (PAGE_ENTRIES - 1)] = (uintptr_t)pc_storage_pt | MAP_WRITE;
    barrier(NULL);
    pdpt[pdpt_index] = (uintptr_t)pc_storage_pd | MAP_WRITE;
    barrier(NULL);
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        __asm__ volatile("invlpg (%0)" :: "r"((uintptr_t)(base + offsets[i])) : "memory");
    }
    return true;
}

enum block_status platform_storage_open(const struct boot_info *info, const struct block_device **dev)
{
    *dev = NULL;
    if (storage.bar != 0) {
        return BLOCK_UNAVAILABLE;
    }
    struct virtio_pci_layout layout;
    enum block_status status = virtio_pci_discover(&layout, config_read32, &storage);
    if (status != BLOCK_OK) {
        return status;
    }
    if (!map_registers(info, &layout)) {
        return BLOCK_UNSUPPORTED;
    }
    storage.memory = info;
    storage.bar = (uintptr_t)layout.bar;
    const struct virtio_blk_io io = {&storage, bar_read, bar_write, bus_master, dma_address, barrier};
    const struct virtio_blk_limits limits = {4096, 30000000};
    status = virtio_blk_init(&pc_storage_disk, &layout, io, limits);
    if (status == BLOCK_OK) {
        *dev = &pc_storage_disk.device;
    }
    return status;
}

enum block_status platform_storage_close(void)
{
    /* Keep the small mapping and arena reserved even if reset fails. */
    return virtio_blk_stop(&pc_storage_disk);
}
