#include "aarch64_boot.h"
#include "boot_endian.h"

static bool read_list(struct boot_ranges *set, const unsigned char *bytes)
{
    const uint32_t count = boot_le32(bytes);

    if (count > AARCH64_BOOT_RANGE_LIMIT || boot_le32(bytes + 4) != 0) {
        return false;
    }
    bytes += 8;
    for (size_t i = 0; i < count; ++i, bytes += 16) {
        set->items[i] = (struct boot_range){boot_le64(bytes), boot_le64(bytes + 8)};
    }
    set->count = count;
    return true;
}

#ifndef AARCH64_BOOT_IMPORT_ONLY
static void write_list(unsigned char *bytes, const struct boot_ranges *set)
{
    boot_put_le32(bytes, (uint32_t)set->count);
    bytes += 8;
    for (size_t i = 0; i < set->count; ++i, bytes += 16) {
        boot_put_le64(bytes, set->items[i].begin);
        boot_put_le64(bytes + 8, set->items[i].end);
    }
}
#endif

static bool contains(const struct boot_ranges *set, uint64_t begin, uint64_t end)
{
    for (size_t i = 0; i < set->count; ++i) {
        if (set->items[i].begin <= begin && end <= set->items[i].end) {
            return true;
        }
    }
    return false;
}

static bool page_address(uint64_t physical)
{
    return physical != 0 && physical % AARCH64_BOOT_PAGE_BYTES == 0 &&
           physical <= UINT64_MAX - AARCH64_BOOT_PAGE_BYTES;
}

/* Both callers have already checked that the record page cannot wrap. */
static bool record_valid(const struct boot_info *info, uint64_t physical, struct boot_range dtb)
{
    struct boot_ranges usable;

    if (info->ram.count > AARCH64_BOOT_RANGE_LIMIT ||
        info->reserved.count > AARCH64_BOOT_RANGE_LIMIT ||
        info->live.count > AARCH64_BOOT_RANGE_LIMIT || !page_address(dtb.begin) ||
        dtb.begin >= dtb.end || dtb.end - dtb.begin < AARCH64_BOOT_DTB_MIN_BYTES ||
        dtb.end - dtb.begin > AARCH64_BOOT_DTB_MAX_BYTES) {
        return false;
    }
    const uint64_t size = dtb.end - dtb.begin;
    const uint64_t rounded = (size + AARCH64_BOOT_PAGE_BYTES - 1) /
                             AARCH64_BOOT_PAGE_BYTES * AARCH64_BOOT_PAGE_BYTES;
    if (rounded > UINT64_MAX - dtb.begin) {
        return false;
    }
    const uint64_t page_end = physical + AARCH64_BOOT_PAGE_BYTES;
    const uint64_t dtb_end = dtb.begin + rounded;

    return (page_end <= dtb.begin || dtb_end <= physical) &&
           contains(&info->live, physical, page_end) &&
           contains(&info->live, dtb.begin, dtb_end) &&
           boot_usable_ranges(info, &usable) && usable.count != 0;
}

bool aarch64_boot_record_read(struct boot_info *info, struct boot_range *dtb,
                              const unsigned char *page, size_t accessible, uint64_t physical)
{
    *info = (struct boot_info){0};
    *dtb = (struct boot_range){0};
    if (!page || accessible < AARCH64_BOOT_PAGE_BYTES || !page_address(physical) ||
        boot_le32(page + AARCH64_BOOT_MAGIC_OFF) != AARCH64_BOOT_MAGIC ||
        boot_le32(page + AARCH64_BOOT_VERSION_OFF) != AARCH64_BOOT_VERSION ||
        boot_le32(page + AARCH64_BOOT_BYTES_OFF) != AARCH64_BOOT_RECORD_BYTES ||
        boot_le32(page + AARCH64_BOOT_FLAGS_OFF) != 0) {
        return false;
    }
    const uint64_t address = boot_le64(page + AARCH64_BOOT_DTB_ADDRESS_OFF);
    const uint64_t size = boot_le64(page + AARCH64_BOOT_DTB_BYTES_OFF);

    if (size > UINT64_MAX - address) {
        return false;
    }
    const struct boot_range blob = {address, address + size};
    if (!read_list(&info->ram, page + AARCH64_BOOT_RAM_OFF) ||
        !read_list(&info->reserved, page + AARCH64_BOOT_RESERVED_OFF) ||
        !read_list(&info->live, page + AARCH64_BOOT_LIVE_OFF) ||
        !record_valid(info, physical, blob)) {
        *info = (struct boot_info){0};
        return false;
    }
    *dtb = blob;
    return true;
}

#ifndef AARCH64_BOOT_IMPORT_ONLY
bool aarch64_boot_record_write(unsigned char *page, size_t accessible, uint64_t physical,
                               const struct boot_info *info, struct boot_range dtb)
{
    if (!page || accessible < AARCH64_BOOT_PAGE_BYTES || !page_address(physical) ||
        !record_valid(info, physical, dtb)) {
        return false;
    }
    for (size_t i = 0; i < AARCH64_BOOT_PAGE_BYTES; ++i) {
        page[i] = 0;
    }
    boot_put_le32(page + AARCH64_BOOT_MAGIC_OFF, AARCH64_BOOT_MAGIC);
    boot_put_le32(page + AARCH64_BOOT_VERSION_OFF, AARCH64_BOOT_VERSION);
    boot_put_le32(page + AARCH64_BOOT_BYTES_OFF, AARCH64_BOOT_RECORD_BYTES);
    boot_put_le64(page + AARCH64_BOOT_DTB_ADDRESS_OFF, dtb.begin);
    boot_put_le64(page + AARCH64_BOOT_DTB_BYTES_OFF, dtb.end - dtb.begin);
    write_list(page + AARCH64_BOOT_RAM_OFF, &info->ram);
    write_list(page + AARCH64_BOOT_RESERVED_OFF, &info->reserved);
    write_list(page + AARCH64_BOOT_LIVE_OFF, &info->live);
    return true;
}
#endif
