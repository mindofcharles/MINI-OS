#include "aarch64_boot.h"
#include "fdt_internal.h"
#include "pci.h"

enum {
    ECAM_BUS_BYTES = 1 << 20,
    RANGE_BYTES = 7 * 4,
    PCI_IO = 0x01000000, PCI_MEM32 = 0x02000000, PCI_MEM64 = 0x03000000,
    PCI_PREFETCHABLE = 0x40000000
};

/* Guard the windows of the pinned 128 MiB virt-11.1 profile, including its
 * low-ECAM option. The DTB still selects the window and gives the translation. */
static const struct boot_range low_ecam = {UINT64_C(0x3f000000), UINT64_C(0x40000000)};
static const struct boot_range high_ecam = {UINT64_C(0x4010000000), UINT64_C(0x4020000000)};
static const struct boot_range low_mmio = {UINT64_C(0x10000000), UINT64_C(0x3eff0000)};
static const struct boot_range high_mmio = {UINT64_C(0x8000000000), UINT64_C(0x10000000000)};
static const struct boot_range io_mmio = {UINT64_C(0x3eff0000), UINT64_C(0x3f000000)};

enum property_id {
    COMPATIBLE, DEVICE_TYPE, STATUS, REG, BUS_RANGE, RANGES, ADDRESS_CELLS, SIZE_CELLS,
    DMA_COHERENT, DMA_NONCOHERENT, DMA_RANGES, IOMMU_MAP, IOMMU_MAP_MASK, IOMMUS, DOMAIN,
    PROPERTY_COUNT
};

struct property { const unsigned char *data; size_t bytes; };

static const char *const keys[PROPERTY_COUNT] = {
    [COMPATIBLE] = "compatible", [DEVICE_TYPE] = "device_type", [STATUS] = "status", [REG] = "reg",
    [BUS_RANGE] = "bus-range", [RANGES] = "ranges", [ADDRESS_CELLS] = "#address-cells",
    [SIZE_CELLS] = "#size-cells", [DMA_COHERENT] = "dma-coherent", [DMA_NONCOHERENT] = "dma-noncoherent",
    [DMA_RANGES] = "dma-ranges", [IOMMU_MAP] = "iommu-map", [IOMMU_MAP_MASK] = "iommu-map-mask",
    [IOMMUS] = "iommus", [DOMAIN] = "linux,pci-domain"
};

static bool make_range(struct boot_range *out, uint64_t begin, uint64_t bytes)
{
    if (bytes == 0 || bytes > UINT64_MAX - begin) {
        return false;
    }
    *out = (struct boot_range){begin, begin + bytes};
    return true;
}

static bool inside(struct boot_range span, struct boot_range window)
{
    return span.begin >= window.begin && span.end <= window.end;
}

static bool overlaps(struct boot_range a, struct boot_range b)
{
    return a.begin < b.end && b.begin < a.end;
}

static bool same_range(struct boot_range a, struct boot_range b)
{
    return a.begin == b.begin && a.end == b.end;
}

static bool string_value(struct property item, const char *expected)
{
    size_t length;
    return item.data != NULL && name_length(item.data, item.bytes, &length) &&
           length + 1 == item.bytes && string_is(item.data, length, expected);
}

static enum block_status match_host(struct property list)
{
    if (list.data == NULL) {
        return BLOCK_UNAVAILABLE;
    }
    if (list.bytes == 0) {
        return BLOCK_UNSUPPORTED;
    }
    bool matched = false;
    while (list.bytes != 0) {
        size_t length;
        if (!name_length(list.data, list.bytes, &length) || length == 0) {
            return BLOCK_UNSUPPORTED;
        }
        matched |= string_is(list.data, length, "pci-host-ecam-generic");
        list.data += length + 1;
        list.bytes -= length + 1;
    }
    return matched ? BLOCK_OK : BLOCK_UNAVAILABLE;
}

static bool ranges_read(struct virt_pci_host *host, struct property ranges)
{
    if (ranges.bytes == 0 || ranges.bytes % RANGE_BYTES != 0 ||
        ranges.bytes / RANGE_BYTES > VIRT_PCI_MEMORY_WINDOWS + 1) {
        return false;
    }
    bool io_seen = false;
    for (size_t i = 0; i < ranges.bytes; i += RANGE_BYTES) {
        const unsigned char *row = ranges.data + i;
        const uint32_t flags = big32(row);
        const uint32_t kind = flags & ~PCI_PREFETCHABLE;
        const uint64_t bytes = big64(row + 20);
        struct virt_pci_window window;
        if (!make_range(&window.bus, big64(row + 4), bytes) ||
            !make_range(&window.cpu, big64(row + 12), bytes) ||
            (kind != PCI_MEM64 && window.bus.end > (UINT64_C(1) << 32))) {
            return false;
        }
        if (flags == PCI_IO) {
            if (io_seen || !inside(window.cpu, io_mmio)) {
                return false;
            }
            io_seen = true;
            continue;
        }
        if ((kind != PCI_MEM32 && kind != PCI_MEM64) || host->count == VIRT_PCI_MEMORY_WINDOWS ||
            (window.bus.begin | window.cpu.begin | bytes) % VIRT_PCI_FUNCTION_BYTES != 0 ||
            !(inside(window.cpu, low_mmio) || (kind == PCI_MEM64 && inside(window.cpu, high_mmio)))) {
            return false;
        }
        for (size_t j = 0; j < host->count; ++j) {
            if (overlaps(window.bus, host->memory[j].bus) || overlaps(window.cpu, host->memory[j].cpu)) {
                return false;
            }
        }
        host->memory[host->count++] = window;
    }
    return host->count != 0;
}

static enum block_status decode_host(struct virt_pci_host *host, const struct property p[PROPERTY_COUNT],
                                     bool root_addresses, bool root_sizes)
{
    const enum block_status match = match_host(p[COMPATIBLE]);
    if (match != BLOCK_OK) {
        return match;
    }
    if (p[STATUS].data != NULL && !string_value(p[STATUS], "okay")) {
        size_t length;
        return name_length(p[STATUS].data, p[STATUS].bytes, &length) && length != 0 &&
               length + 1 == p[STATUS].bytes ? BLOCK_UNAVAILABLE : BLOCK_UNSUPPORTED;
    }
    if (!root_addresses || !root_sizes || !string_value(p[DEVICE_TYPE], "pci") ||
        p[ADDRESS_CELLS].bytes != 4 || big32(p[ADDRESS_CELLS].data) != 3 ||
        p[SIZE_CELLS].bytes != 4 || big32(p[SIZE_CELLS].data) != 2 ||
        p[BUS_RANGE].bytes != 8 || big32(p[BUS_RANGE].data) != 0 || big32(p[BUS_RANGE].data + 4) >= 256 ||
        p[REG].bytes != 16 || p[DMA_COHERENT].data == NULL || p[DMA_COHERENT].bytes != 0 ||
        p[DMA_NONCOHERENT].data != NULL || p[DMA_RANGES].bytes != 0 || p[IOMMU_MAP].data != NULL ||
        p[IOMMU_MAP_MASK].data != NULL || p[IOMMUS].data != NULL ||
        (p[DOMAIN].data != NULL && (p[DOMAIN].bytes != 4 || big32(p[DOMAIN].data) != 0))) {
        return BLOCK_UNSUPPORTED;
    }
    const uint64_t bytes = big64(p[REG].data + 8);
    if (bytes != ((uint64_t)big32(p[BUS_RANGE].data + 4) + 1) * ECAM_BUS_BYTES ||
        !make_range(&host->ecam, big64(p[REG].data), bytes) ||
        !(same_range(host->ecam, low_ecam) || same_range(host->ecam, high_ecam)) ||
        !ranges_read(host, p[RANGES])) {
        return BLOCK_UNSUPPORTED;
    }
    return BLOCK_OK;
}

enum block_status virt_fdt_pci(struct virt_pci_host *host, const unsigned char *blob, size_t bytes)
{
    if (host == NULL) {
        return BLOCK_INVALID_ARGUMENT;
    }
    *host = (struct virt_pci_host){0};
    if (!blob || bytes < FDT_HEADER_SIZE || bytes > AARCH64_BOOT_DTB_MAX_BYTES ||
        big32(blob) != UINT32_C(0xd00dfeed) || big32(blob + 4) != bytes ||
        big32(blob + 20) != 17 || big32(blob + 24) != 16) {
        return BLOCK_UNSUPPORTED;
    }
    /* The handoff reader owns the reservation block. Read only the two
     * sections needed for PCI, and bound them again before walking them. */
    const size_t structure = big32(blob + 8), strings_offset = big32(blob + 12);
    const size_t strings_size = big32(blob + 32), structure_size = big32(blob + 36);
    if (structure < FDT_HEADER_SIZE || structure % 4 != 0 || structure > bytes ||
        structure_size > bytes - structure || strings_offset < structure + structure_size ||
        strings_offset > bytes || strings_size > bytes - strings_offset) {
        return BLOCK_UNSUPPORTED;
    }

    struct cursor c = {blob + structure, blob + structure + structure_size};
    const unsigned char *strings = blob + strings_offset;
    struct virt_pci_host found = {0};
    struct property candidate[PROPERTY_COUNT] = {0};
    unsigned int depth = 0;
    bool root_seen = false, root_children = false, node_children = false;
    bool root_addresses = false, root_sizes = false;
    uint32_t token;
    while (word(&c, &token)) {
        if (token == FDT_BEGIN_NODE) {
            size_t length;
            if (depth == FDT_DEPTH_LIMIT || !name_length(c.next, (size_t)(c.end - c.next), &length) ||
                !padded(&c, length + 1) || (depth == 0 ? root_seen || length != 0 : length == 0)) {
                return BLOCK_UNSUPPORTED;
            }
            root_seen = true;
            if (++depth == 2) {
                root_children = true;
                node_children = false;
                for (size_t i = 0; i < PROPERTY_COUNT; ++i) {
                    candidate[i] = (struct property){0};
                }
            } else if (depth == 3) {
                node_children = true;
            }
        } else if (token == FDT_END_NODE) {
            if (depth == 0) {
                return BLOCK_UNSUPPORTED;
            }
            if (depth-- == 2) {
                struct virt_pci_host decoded = {0};
                const enum block_status status = decode_host(&decoded, candidate, root_addresses, root_sizes);
                if (status == BLOCK_OK && found.count == 0) {
                    found = decoded;
                } else if (status != BLOCK_UNAVAILABLE) {
                    return BLOCK_UNSUPPORTED;
                }
            }
        } else if (token == FDT_PROP) {
            uint32_t size, offset;
            size_t length;
            if (depth == 0 || !word(&c, &size) || !word(&c, &offset) || offset >= strings_size ||
                !name_length(strings + offset, strings_size - offset, &length) || length == 0) {
                return BLOCK_UNSUPPORTED;
            }
            const struct property p = {c.next, size};
            if (!padded(&c, size) || (depth == 1 && root_children) || (depth == 2 && node_children)) {
                return BLOCK_UNSUPPORTED;
            }
            if (depth == 1) {
                bool *flag = string_is(strings + offset, length, keys[ADDRESS_CELLS]) ? &root_addresses :
                             string_is(strings + offset, length, keys[SIZE_CELLS]) ? &root_sizes : NULL;
                if (flag != NULL) {
                    if (*flag || size != 4 || big32(p.data) != 2) {
                        return BLOCK_UNSUPPORTED;
                    }
                    *flag = true;
                }
            } else if (depth == 2) {
                for (size_t i = 0; i < PROPERTY_COUNT; ++i) {
                    if (string_is(strings + offset, length, keys[i])) {
                        if (candidate[i].data != NULL) {
                            return BLOCK_UNSUPPORTED;
                        }
                        candidate[i] = p;
                        break;
                    }
                }
            }
        } else if (token == FDT_END) {
            if (!root_seen || depth != 0 || c.next != c.end) {
                return BLOCK_UNSUPPORTED;
            }
            *host = found;
            return found.count != 0 ? BLOCK_OK : BLOCK_UNAVAILABLE;
        } else if (token != FDT_NOP) {
            return BLOCK_UNSUPPORTED;
        }
    }
    return BLOCK_UNSUPPORTED;
}

bool virt_pci_translate_bar(const struct virt_pci_host *host, uint64_t bus, size_t bytes,
                            struct boot_range *cpu)
{
    if (cpu == NULL) {
        return false;
    }
    struct boot_range span;
    *cpu = (struct boot_range){0};
    if (host == NULL || host->count > VIRT_PCI_MEMORY_WINDOWS || !make_range(&span, bus, bytes)) {
        return false;
    }
    for (size_t i = 0; i < host->count; ++i) {
        const struct virt_pci_window win = host->memory[i];
        if (inside(span, win.bus) && win.cpu.begin < win.cpu.end) {
            const uint64_t delta = span.begin - win.bus.begin;
            const uint64_t extent = win.cpu.end - win.cpu.begin;
            if (delta < extent && bytes <= extent - delta) {
                const uint64_t start = win.cpu.begin + delta;
                *cpu = (struct boot_range){start, start + bytes};
                return true;
            }
        }
    }
    return false;
}
