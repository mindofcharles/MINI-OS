#include "boot_endian.h"
#include "efi_memory.h"

enum {
    LOADER_DATA = 2,
    BOOT_SERVICES_DATA = 4,
    CONVENTIONAL_MEMORY = 7,
    ACPI_RECLAIM_MEMORY = 9,
    PHYSICAL_OFF = 8,
    PAGE_COUNT_OFF = 24,
    ATTRIBUTES_OFF = 32
};

#define EFI_MEMORY_RUNTIME UINT64_C(0x8000000000000000)
#define EFI_MEMORY_RP UINT64_C(0x2000)
#define EFI_MEMORY_WP UINT64_C(0x1000)

static bool ordinary(const unsigned char *descriptor)
{
    const uint64_t excluded = EFI_MEMORY_RUNTIME |
                              UINT64_C(0x40000) | /* Specific purpose */
                              UINT64_C(0x20000) | /* Read only */
                              UINT64_C(0x8000) |  /* Nonvolatile */
                              EFI_MEMORY_RP | EFI_MEMORY_WP;

    return (boot_le64(descriptor + ATTRIBUTES_OFF) & excluded) == 0;
}

static bool live_valid(const struct boot_ranges *live)
{
    if (live->count == 0 || live->count > BOOT_RANGE_CAPACITY) {
        return false;
    }
    for (size_t i = 0; i < live->count; ++i) {
        const struct boot_range part = live->items[i];
        if (part.begin >= part.end || part.begin % EFI_MAP_PAGE_BYTES != 0 ||
            part.end % EFI_MAP_PAGE_BYTES != 0 ||
            (i != 0 && live->items[i - 1].end >= part.begin)) {
            return false;
        }
    }
    return true;
}

/* Firmware order is not part of the contract. Order indices rather than copy
 * entire descriptors; adjacent intervals are normalized before counting. */
static bool order_map(uint16_t *order, const unsigned char *map, size_t count, size_t stride)
{
    for (size_t i = 0; i < count; ++i) {
        const unsigned char *d = map + i * stride;
        const uint64_t begin = boot_le64(d + PHYSICAL_OFF);
        const uint64_t pages = boot_le64(d + PAGE_COUNT_OFF);

        if (begin % EFI_MAP_PAGE_BYTES != 0 || pages == 0 ||
            pages > (UINT64_MAX - begin) / EFI_MAP_PAGE_BYTES) {
            return false;
        }
        size_t slot = i;
        while (slot > 0 &&
               boot_le64(map + order[slot - 1] * stride + PHYSICAL_OFF) > begin) {
            order[slot] = order[slot - 1];
            --slot;
        }
        order[slot] = (uint16_t)i;
    }
    uint64_t previous_end = 0;
    for (size_t i = 0; i < count; ++i) {
        const unsigned char *d = map + order[i] * stride;
        const uint64_t begin = boot_le64(d + PHYSICAL_OFF);
        if (begin < previous_end) {
            return false;
        }
        previous_end = begin + boot_le64(d + PAGE_COUNT_OFF) * EFI_MAP_PAGE_BYTES;
    }
    return true;
}

static bool map_valid(const unsigned char *map, size_t bytes, size_t stride, uint32_t version)
{
    return map && version == EFI_MAP_DESCRIPTOR_VERSION && bytes <= EFI_MAP_BYTE_LIMIT &&
           stride >= EFI_MAP_DESCRIPTOR_BYTES && stride % 8 == 0 && bytes >= stride &&
           bytes % stride == 0 && bytes / stride <= EFI_MAP_DESCRIPTOR_LIMIT;
}

bool efi_memory_dtb_backed(const unsigned char *map, size_t bytes, size_t stride,
                           uint32_t version, uint64_t address, uint64_t length)
{
    uint16_t order[EFI_MAP_DESCRIPTOR_LIMIT];
    if (!map_valid(map, bytes, stride, version) || length == 0 || length > UINT64_MAX - address ||
        !order_map(order, map, bytes / stride, stride)) {
        return false;
    }
    for (size_t i = 0; i < bytes / stride; ++i) {
        const unsigned char *d = map + order[i] * stride;
        const uint64_t begin = boot_le64(d + PHYSICAL_OFF);
        const uint64_t end = begin + boot_le64(d + PAGE_COUNT_OFF) * EFI_MAP_PAGE_BYTES;
        if (begin <= address && address + length <= end) {
            const uint32_t type = boot_le32(d);
            return (type == BOOT_SERVICES_DATA || type == ACPI_RECLAIM_MEMORY) &&
                   (boot_le64(d + ATTRIBUTES_OFF) & (EFI_MEMORY_RUNTIME | EFI_MEMORY_RP)) == 0;
        }
    }
    return false;
}

static bool convert(struct boot_info *info, const unsigned char *map, size_t count,
                    size_t stride, const struct boot_ranges *live)
{
    uint16_t order[EFI_MAP_DESCRIPTOR_LIMIT];
    uint64_t cursor = live->items[0].begin;
    size_t claim = 0;

    if (!order_map(order, map, count, stride)) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        const unsigned char *d = map + order[i] * stride;
        const uint64_t begin = boot_le64(d + PHYSICAL_OFF);
        const uint64_t end = begin + boot_le64(d + PAGE_COUNT_OFF) * EFI_MAP_PAGE_BYTES;
        const uint32_t type = boot_le32(d);
        const bool eligible = type == CONVENTIONAL_MEMORY && ordinary(d);

        if (!boot_range_add(eligible ? &info->ram : &info->reserved, begin, end)) {
            return false;
        }
        while (claim < live->count && cursor < end) {
            if (cursor < begin || type != LOADER_DATA || !ordinary(d)) {
                return false;
            }
            const uint64_t claim_end = live->items[claim].end;
            const uint64_t covered = claim_end < end ? claim_end : end;
            /* Only the proven live part is RAM for ownership validation.
             * The whole descriptor remains excluded in the initial policy. */
            if (!boot_range_add(&info->ram, cursor, covered)) {
                return false;
            }
            cursor = covered;
            if (cursor == claim_end && ++claim < live->count) {
                cursor = live->items[claim].begin;
            }
        }
    }
    struct boot_ranges usable;
    info->live = *live;
    return claim == live->count && boot_usable_ranges(info, &usable) && usable.count != 0;
}

bool efi_memory_read(struct boot_info *info, const unsigned char *map, size_t bytes,
                     size_t stride, uint32_t version, const struct boot_ranges *live)
{
    *info = (struct boot_info){0};
    if (!map_valid(map, bytes, stride, version) || !live || !live_valid(live)) {
        return false;
    }
    if (!convert(info, map, bytes / stride, stride, live)) {
        *info = (struct boot_info){0};
        return false;
    }
    return true;
}
