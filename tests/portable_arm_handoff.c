#include "aarch64_boot.h"
#include "boot_endian.h"
#include "efi_memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "portable AArch64 handoff test line %d: %s\n", __LINE__, #condition); \
    exit(1); \
} } while (0)

static bool item(const struct boot_ranges *set, size_t i, uint64_t begin, uint64_t end)
{
    return i < set->count && set->items[i].begin == begin && set->items[i].end == end;
}

static void rejected_record(const unsigned char *page, size_t bytes, uint64_t physical)
{
    struct boot_info out = {.ram.count = 1, .reserved.count = 1, .live.count = 1};
    struct boot_range dtb = {1, 2};
    CHECK(!aarch64_boot_record_read(&out, &dtb, page, bytes, physical));
    CHECK(out.ram.count == 0 && out.reserved.count == 0 && out.live.count == 0);
    CHECK(dtb.begin == 0 && dtb.end == 0);
}

static void test_record(void)
{
    const uint64_t physical = 0x40400000;
    const struct boot_range dtb = {0x41000000, 0x41101000};
    struct boot_info in = {0}, out;
    struct boot_range decoded;
    unsigned char page[AARCH64_BOOT_PAGE_BYTES], bad[AARCH64_BOOT_PAGE_BYTES];
    struct boot_ranges usable;

    CHECK(boot_range_add(&in.ram, 0x40200000, 0x42000000));
    CHECK(boot_range_add(&in.reserved, 0x40d00000, 0x40d02000));
    CHECK(boot_range_add(&in.live, physical, physical + AARCH64_BOOT_PAGE_BYTES));
    CHECK(boot_range_add(&in.live, dtb.begin, dtb.end));
    CHECK(boot_range_add(&in.live, 0x40200000, 0x40209000));
    memset(page, 0xa5, sizeof(page));
    CHECK(aarch64_boot_record_write(page, sizeof(page), physical, &in, dtb));
    CHECK(memcmp(page, "ABHF\x01\0\0\0\x38\x06\0\0", 12) == 0);
    CHECK(page[sizeof(page) - 1] == 0);
    CHECK(aarch64_boot_record_read(&out, &decoded, page, sizeof(page), physical));
    CHECK(decoded.begin == dtb.begin && decoded.end == dtb.end &&
          out.live.count == 3 && item(&out.live, 1, physical, physical + AARCH64_BOOT_PAGE_BYTES));
    CHECK(boot_usable_ranges(&out, &usable));
    CHECK(usable.count == 4 && item(&usable, 0, 0x40209000, physical) &&
          item(&usable, 1, physical + AARCH64_BOOT_PAGE_BYTES, 0x40d00000) &&
          item(&usable, 2, 0x40d02000, dtb.begin) &&
          item(&usable, 3, dtb.end, 0x42000000));

    for (size_t len = 0; len < sizeof(page); ++len) {
        rejected_record(page, len, physical);
    }
    rejected_record(NULL, sizeof(page), physical);
    rejected_record(page, sizeof(page), physical + 1);
    rejected_record(page, sizeof(page), UINT64_MAX - 4095);
    rejected_record(page, sizeof(page), physical + AARCH64_BOOT_PAGE_BYTES);

    const struct {
        size_t offset;
        uint32_t value;
    } mutations[] = {
        {AARCH64_BOOT_MAGIC_OFF, 0},
        {AARCH64_BOOT_VERSION_OFF, 2},
        {AARCH64_BOOT_BYTES_OFF, AARCH64_BOOT_RECORD_BYTES + 1},
        {AARCH64_BOOT_FLAGS_OFF, 1},
        {AARCH64_BOOT_DTB_BYTES_OFF, 39},
        {AARCH64_BOOT_DTB_BYTES_OFF, AARCH64_BOOT_DTB_MAX_BYTES + 1},
        {AARCH64_BOOT_DTB_ADDRESS_OFF, 0x41000001},
        {AARCH64_BOOT_DTB_ADDRESS_OFF, (uint32_t)physical}, /* Aliases the record. */
        {AARCH64_BOOT_RAM_OFF, AARCH64_BOOT_RANGE_LIMIT + 1},
        {AARCH64_BOOT_RESERVED_OFF + 4, 1},
        {AARCH64_BOOT_LIVE_OFF + 8 + 16, 0x40209000}, /* Adjacent, not canonical. */
        {AARCH64_BOOT_LIVE_OFF + 8 + 32 + 8, 0x41100fff} /* Last DTB page not owned. */
    };
    for (size_t i = 0; i < sizeof(mutations) / sizeof(mutations[0]); ++i) {
        memcpy(bad, page, sizeof(bad));
        boot_put_le32(bad + mutations[i].offset, mutations[i].value);
        rejected_record(bad, sizeof(bad), physical);
    }
    memcpy(bad, page, sizeof(bad));
    boot_put_le64(bad + AARCH64_BOOT_DTB_ADDRESS_OFF, UINT64_MAX - 4095);
    rejected_record(bad, sizeof(bad), physical);

    memcpy(bad, page, sizeof(bad));
    CHECK(!aarch64_boot_record_write(bad, sizeof(bad), physical, &in,
                                      (struct boot_range){physical, physical + 64}));
    CHECK(memcmp(bad, page, sizeof(page)) == 0);
    in.live.items[2].end--;
    CHECK(!aarch64_boot_record_write(bad, sizeof(bad), physical, &in, dtb));
    CHECK(memcmp(bad, page, sizeof(page)) == 0);
}

enum { EFI_STRIDE = 48, PAGE = EFI_MAP_PAGE_BYTES };

static void efi(unsigned char *d, uint32_t type, uint64_t begin, uint64_t pages, uint64_t attributes)
{
    /* Deliberately leave nonzero bytes in the descriptor extension. */
    memset(d, 0xa5, EFI_STRIDE);
    boot_put_le32(d, type);
    boot_put_le64(d + 8, begin);
    boot_put_le64(d + 24, pages);
    boot_put_le64(d + 32, attributes);
}

static void rejected_efi(const unsigned char *map, size_t bytes, size_t stride,
                         uint32_t version, const struct boot_ranges *live)
{
    struct boot_info out = {.ram.count = 1, .reserved.count = 1, .live.count = 1};
    CHECK(!efi_memory_read(&out, map, bytes, stride, version, live));
    CHECK(out.ram.count == 0 && out.reserved.count == 0 && out.live.count == 0);
}

static void test_efi_map(void)
{
    const uint64_t base = 0x40000000;
    const uint64_t high = UINT64_C(0x100002000);
    unsigned char map[10 * EFI_STRIDE], bad[sizeof(map)];
    struct boot_info out;
    struct boot_ranges live = {0}, usable;

    efi(map + 0 * EFI_STRIDE, 11, 0x09010000, 1, UINT64_C(0x8000000000000001));
    efi(map + 1 * EFI_STRIDE, 7, base + 8 * PAGE, 10, 8);
    efi(map + 2 * EFI_STRIDE, 2, base + 4 * PAGE, 2, 8);
    efi(map + 3 * EFI_STRIDE, 2, base + 6 * PAGE, 2, 8);
    efi(map + 4 * EFI_STRIDE, 7, base, 4, 8);
    efi(map + 5 * EFI_STRIDE, 7, base + 18 * PAGE, 1, UINT64_C(0x8000000000000008));
    efi(map + 6 * EFI_STRIDE, 7, base + 19 * PAGE, 1, 0x40008);
    efi(map + 7 * EFI_STRIDE, 7, base + 20 * PAGE, 4, 8);
    efi(map + 8 * EFI_STRIDE, UINT32_MAX, base + 24 * PAGE, 1, 8);
    efi(map + 9 * EFI_STRIDE, 7, high, 2, 8);
    CHECK(boot_range_add(&live, base + 5 * PAGE, base + 7 * PAGE));
    CHECK(efi_memory_read(&out, map, sizeof(map), EFI_STRIDE, 1, &live));
    CHECK(out.ram.count == 5 && item(&out.ram, 1, base + 5 * PAGE, base + 7 * PAGE));
    CHECK(out.live.count == 1 && item(&out.live, 0, base + 5 * PAGE, base + 7 * PAGE));
    CHECK(out.reserved.count == 4 && item(&out.reserved, 1, base + 4 * PAGE, base + 8 * PAGE) &&
          item(&out.reserved, 2, base + 18 * PAGE, base + 20 * PAGE) &&
          item(&out.reserved, 3, base + 24 * PAGE, base + 25 * PAGE));
    CHECK(boot_usable_ranges(&out, &usable));
    CHECK(usable.count == 4 && item(&usable, 0, base, base + 4 * PAGE) &&
          item(&usable, 1, base + 8 * PAGE, base + 18 * PAGE) &&
          item(&usable, 2, base + 20 * PAGE, base + 24 * PAGE) &&
          item(&usable, 3, high, high + 2 * PAGE));

    rejected_efi(map, sizeof(map) - 1, EFI_STRIDE, 1, &live);
    rejected_efi(map, sizeof(map), 0, 1, &live);
    rejected_efi(map, sizeof(map), 39, 1, &live);
    rejected_efi(map, sizeof(map), EFI_STRIDE, 2, &live);

    memcpy(bad, map, sizeof(map));
    efi(bad, 5, base + 2 * PAGE, 1, UINT64_C(0x8000000000000008));
    rejected_efi(bad, sizeof(bad), EFI_STRIDE, 1, &live); /* Overlap with conventional RAM. */
    efi(bad, 7, UINT64_MAX - (PAGE - 1), 1, 8);
    rejected_efi(bad, sizeof(bad), EFI_STRIDE, 1, &live);
    efi(bad, 7, base + 1, 1, 8);
    rejected_efi(bad, sizeof(bad), EFI_STRIDE, 1, &live);
    efi(bad, 7, 0x09010000, 0, 8);
    rejected_efi(bad, sizeof(bad), EFI_STRIDE, 1, &live);

    memcpy(bad, map, sizeof(map));
    efi(bad + 3 * EFI_STRIDE, 2, base + 7 * PAGE, 1, 8);
    rejected_efi(bad, sizeof(bad), EFI_STRIDE, 1, &live); /* Gap in live allocation. */
    efi(bad + 3 * EFI_STRIDE, 2, base + 6 * PAGE, 2, UINT64_C(0x8000000000000008));
    rejected_efi(bad, sizeof(bad), EFI_STRIDE, 1, &live); /* Runtime is never owned. */
    live.items[0] = (struct boot_range){base + 2 * PAGE, base + 4 * PAGE};
    rejected_efi(map, sizeof(map), EFI_STRIDE, 1, &live); /* Not an allocated LoaderData range. */
    live.items[0].begin++;
    rejected_efi(map, sizeof(map), EFI_STRIDE, 1, &live);
}

static void test_dtb_source(void)
{
    const uint64_t base = 0x47ef2000;
    const uint64_t length = 0x101000;
    unsigned char map[2 * EFI_STRIDE];
    efi(map, 4, base, length / PAGE, 8);
    efi(map + EFI_STRIDE, 7, base - PAGE, 1, 8);
    CHECK(efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base, length));
    CHECK(!efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base, length + 1));
    CHECK(!efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base - 8, 40));
    CHECK(!efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base, 0));
    CHECK(!efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base, UINT64_MAX));
    efi(map, 9, base, length / PAGE, 8);
    CHECK(efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base, length));
    efi(map, 9, base, length / PAGE, 0x2008);
    CHECK(!efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base, 40));
    efi(map, 9, base, length / PAGE, UINT64_C(0x8000000000000008));
    CHECK(!efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base, 40));
    efi(map, 11, base, length / PAGE, 8);
    CHECK(!efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base, 40));
    efi(map, 9, base, length / PAGE, 8);
    efi(map + EFI_STRIDE, 7, base + PAGE, 1, 8);
    CHECK(!efi_memory_dtb_backed(map, sizeof(map), EFI_STRIDE, 1, base, 40));
}

static void test_map_capacity(void)
{
    const uint64_t base = 0x40000000;
    unsigned char map[(EFI_MAP_DESCRIPTOR_LIMIT + 1) * EFI_STRIDE];
    struct boot_info out;
    struct boot_ranges live = {0}, usable;

    /* More raw descriptors than the record can hold, but only two policy
     * intervals. Reverse order must not force temporary capacity failures. */
    efi(map, 2, base + (EFI_MAP_DESCRIPTOR_LIMIT - 1) * PAGE, 1, 8);
    for (size_t i = 1; i < EFI_MAP_DESCRIPTOR_LIMIT; ++i) {
        efi(map + i * EFI_STRIDE, 7, base + (EFI_MAP_DESCRIPTOR_LIMIT - 1 - i) * PAGE, 1, 8);
    }
    efi(map + EFI_MAP_DESCRIPTOR_LIMIT * EFI_STRIDE, 7, base + EFI_MAP_DESCRIPTOR_LIMIT * PAGE, 1, 8);
    CHECK(boot_range_add_size(&live, base + (EFI_MAP_DESCRIPTOR_LIMIT - 1) * PAGE, PAGE));
    CHECK(efi_memory_read(&out, map, EFI_MAP_DESCRIPTOR_LIMIT * EFI_STRIDE, EFI_STRIDE, 1, &live));
    CHECK(boot_usable_ranges(&out, &usable) && usable.count == 1 &&
          item(&usable, 0, base, base + (EFI_MAP_DESCRIPTOR_LIMIT - 1) * PAGE));
    rejected_efi(map, sizeof(map), EFI_STRIDE, 1, &live);

    live = (struct boot_ranges){0};
    CHECK(boot_range_add_size(&live, base + 512 * PAGE, PAGE));
    efi(map, 2, base + 512 * PAGE, 1, 8);
    for (size_t i = 1; i <= BOOT_RANGE_CAPACITY + 1; ++i) {
        efi(map + i * EFI_STRIDE, 7, base + i * 2 * PAGE, 1, 8);
    }
    rejected_efi(map, (BOOT_RANGE_CAPACITY + 2) * EFI_STRIDE, EFI_STRIDE, 1, &live);
}

int main(void)
{
    test_record();
    test_efi_map();
    test_dtb_source();
    test_map_capacity();
    puts("AArch64 boot record and EFI memory conversion: PASS");
    return 0;
}
