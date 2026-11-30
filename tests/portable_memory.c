#include "boot_sources.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "portable memory test line %d: %s\n", __LINE__, #condition); \
    exit(1); \
} } while (0)

static bool span(const struct boot_ranges *set, size_t i, uint64_t begin, uint64_t end)
{
    return i < set->count && set->items[i].begin == begin && set->items[i].end == end;
}

static void test_ranges(void)
{
    struct boot_ranges set = {0};
    CHECK(boot_range_add(&set, 30, 40));
    CHECK(boot_range_add(&set, 10, 20));
    CHECK(boot_range_add(&set, 50, 60));
    CHECK(boot_range_add(&set, 20, 52));
    CHECK(set.count == 1 && span(&set, 0, 10, 60));
    CHECK(!boot_range_add(&set, 7, 7) && !boot_range_add_size(&set, UINT64_MAX - 7, 8));
    CHECK(set.count == 1 && span(&set, 0, 10, 60));

    set.count = 0;
    for (size_t i = 0; i < BOOT_RANGE_CAPACITY; ++i) {
        CHECK(boot_range_add_size(&set, 2 * i, 1));
    }
    CHECK(!boot_range_add_size(&set, 2 * BOOT_RANGE_CAPACITY, 1));
    CHECK(set.count == BOOT_RANGE_CAPACITY && span(&set, 0, 0, 1));
    CHECK(boot_range_add(&set, 0, 2 * BOOT_RANGE_CAPACITY));
    CHECK(set.count == 1 && span(&set, 0, 0, 2 * BOOT_RANGE_CAPACITY));
}

static void test_handoff(void)
{
    struct boot_info info = {0};
    struct boot_ranges available;
    CHECK(boot_range_add(&info.ram, 400, 500) && boot_range_add(&info.ram, 100, 300));
    CHECK(boot_range_add(&info.reserved, 180, 200) && boot_range_add(&info.reserved, 90, 110));
    CHECK(boot_range_add(&info.reserved, 290, 420));
    CHECK(boot_range_add(&info.live, 110, 120) && boot_range_add(&info.live, 199, 205));
    CHECK(boot_usable_ranges(&info, &available));
    CHECK(available.count == 3 && span(&available, 0, 120, 180) &&
          span(&available, 1, 205, 290) && span(&available, 2, 420, 500));
    CHECK(boot_range_add(&info.live, 298, 302));
    CHECK(!boot_usable_ranges(&info, &available) && available.count == 0);

    info = (struct boot_info){0};
    CHECK(boot_range_add(&info.ram, 0, 2 * BOOT_RANGE_CAPACITY + 2));
    CHECK(boot_range_add(&info.live, 1, 2));
    for (size_t i = 0; i < BOOT_RANGE_CAPACITY; ++i) {
        CHECK(boot_range_add_size(&info.reserved, 2 * i + 1, 1));
    }
    /* The result would have 33 pieces, even though the input lists fit. */
    CHECK(!boot_usable_ranges(&info, &available) && available.count == 0);
    info.reserved.count = BOOT_RANGE_CAPACITY + 1;
    CHECK(!boot_usable_ranges(&info, &available) && available.count == 0);
}

static void write_le(unsigned char *p, uint64_t value, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        p[i] = (unsigned char)value;
        value >>= 8;
    }
}

static void e820(unsigned char *p, uint64_t start, uint64_t bytes,
                 uint32_t type, uint32_t attributes)
{
    write_le(p, start, 8);
    write_le(p + 8, bytes, 8);
    write_le(p + 16, type, 4);
    write_le(p + 20, attributes, 4);
}

static void test_e820(void)
{
    const uint64_t base = UINT64_C(0x100000000);
    unsigned char records[4 * 24] = {0};
    struct boot_info info = {0};
    struct boot_ranges available;

    e820(records, base + 0x1000, 0x1000, 7, 1);
    e820(records + 24, base, 0x8000, 1, 1);
    e820(records + 48, base + 0x4000, 0x1000, 1, 0);
    e820(records + 72, UINT64_MAX, 0, 1, 1);
    CHECK(pc_e820_read(&info, records, sizeof(records), 4));
    CHECK(boot_range_add(&info.live, base, base + 0x1000));
    CHECK(boot_usable_ranges(&info, &available));
    CHECK(available.count == 2 && span(&available, 0, base + 0x2000, base + 0x4000) &&
          span(&available, 1, base + 0x5000, base + 0x8000));
    CHECK(!pc_e820_read(&info, records, sizeof(records) - 1, 4));
    CHECK(!pc_e820_read(&info, records, sizeof(records), 0));
    CHECK(!pc_e820_read(&info, records, sizeof(records), 33));
    info = (struct boot_info){0};
    e820(records + 72, UINT64_MAX, 1, 2, 1);
    CHECK(!pc_e820_read(&info, records, sizeof(records), 4));
}

enum {
    FDT_STRUCTURE = 72,
    NAME_ADDRESS = 0,
    NAME_SIZE = NAME_ADDRESS + sizeof("#address-cells"),
    NAME_TYPE = NAME_SIZE + sizeof("#size-cells"),
    NAME_REG = NAME_TYPE + sizeof("device_type"),
    NAME_STATUS = NAME_REG + sizeof("reg")
};

struct fdt_fixture {
    unsigned char blob[512];
    size_t used, reg, structure_end;
};

static void write_be32(unsigned char *p, uint32_t value)
{
    for (size_t i = 4; i != 0;) {
        p[--i] = (unsigned char)value;
        value >>= 8;
    }
}

static void write_be64(unsigned char *p, uint64_t value)
{
    write_be32(p, (uint32_t)(value >> 32));
    write_be32(p + 4, (uint32_t)value);
}

static void append_word(struct fdt_fixture *fdt, uint32_t word)
{
    CHECK(fdt->used + 4 <= sizeof(fdt->blob));
    write_be32(fdt->blob + fdt->used, word);
    fdt->used += 4;
}

static void append_data(struct fdt_fixture *fdt, const void *bytes, size_t count)
{
    CHECK(fdt->used + count + 3 <= sizeof(fdt->blob));
    memcpy(fdt->blob + fdt->used, bytes, count);
    fdt->used += count + (4 - count % 4) % 4;
}

static void begin_node(struct fdt_fixture *fdt, const char *name)
{
    append_word(fdt, 1);
    append_data(fdt, name, strlen(name) + 1);
}

static void property(struct fdt_fixture *fdt, uint32_t name, const void *data, uint32_t bytes)
{
    append_word(fdt, 3);
    append_word(fdt, bytes);
    append_word(fdt, name);
    append_data(fdt, data, bytes);
}

static void memory_node(struct fdt_fixture *fdt, const char *name, uint64_t base,
                        uint64_t size, bool disabled)
{
    unsigned char reg[16];
    write_be64(reg, base);
    write_be64(reg + 8, size);
    begin_node(fdt, name);
    property(fdt, NAME_TYPE, "memory", sizeof("memory"));
    if (!disabled) {
        fdt->reg = fdt->used + 12;
    }
    property(fdt, NAME_REG, reg, sizeof(reg));
    if (disabled) {
        property(fdt, NAME_STATUS, "disabled", sizeof("disabled"));
    }
    append_word(fdt, 2);
}

static struct fdt_fixture make_fdt(bool reserved_node, bool disabled_memory)
{
    static const char names[] = "#address-cells\0#size-cells\0device_type\0reg\0status";
    static const unsigned char cells[4] = {0, 0, 0, 2};
    struct fdt_fixture fdt = {.used = FDT_STRUCTURE};

    write_be64(fdt.blob + 40, 0x40101000);
    write_be64(fdt.blob + 48, 0x1000);
    begin_node(&fdt, "");
    property(&fdt, NAME_ADDRESS, cells, sizeof(cells));
    property(&fdt, NAME_SIZE, cells, sizeof(cells));
    memory_node(&fdt, "memory@40000000", 0x40000000, 0x02000000, false);
    if (disabled_memory) {
        memory_node(&fdt, "memory@40300000", 0x40300000, 0x10000, true);
    }
    if (reserved_node) {
        begin_node(&fdt, "reserved-memory");
        append_word(&fdt, 2);
    }
    append_word(&fdt, 2);
    append_word(&fdt, 9);
    fdt.structure_end = fdt.used;
    append_data(&fdt, names, sizeof(names));

    write_be32(fdt.blob, UINT32_C(0xd00dfeed));
    write_be32(fdt.blob + 4, (uint32_t)fdt.used);
    write_be32(fdt.blob + 8, FDT_STRUCTURE);
    write_be32(fdt.blob + 12, (uint32_t)fdt.structure_end);
    write_be32(fdt.blob + 16, 40);
    write_be32(fdt.blob + 20, 17);
    write_be32(fdt.blob + 24, 16);
    write_be32(fdt.blob + 32, sizeof(names));
    write_be32(fdt.blob + 36, (uint32_t)(fdt.structure_end - FDT_STRUCTURE));
    return fdt;
}

static bool fdt_valid(const struct fdt_fixture *fixture, size_t accessible, uint64_t physical)
{
    struct boot_info info = {0};
    return virt_fdt_read(&info, fixture->blob, accessible, physical);
}

static void test_fdt(void)
{
    const struct fdt_fixture good = make_fdt(false, true);
    struct boot_info info = {0};
    struct boot_ranges available;

    CHECK(virt_fdt_read(&info, good.blob, good.used, 0x40000000));
    CHECK(boot_range_add(&info.live, 0x40200000, 0x40204000));
    CHECK(boot_usable_ranges(&info, &available));
    CHECK(available.count == 4 && span(&available, 0, 0x40000000 + good.used, 0x40101000) &&
          span(&available, 1, 0x40102000, 0x40200000) &&
          span(&available, 2, 0x40204000, 0x40300000) &&
          span(&available, 3, 0x40310000, 0x42000000));

    for (size_t i = 0; i < good.used; ++i) {
        CHECK(!fdt_valid(&good, i, 0x40000000));
    }
    CHECK(!fdt_valid(&good, good.used, UINT64_MAX - 16));
    struct fdt_fixture bad = make_fdt(true, false);
    CHECK(!fdt_valid(&bad, bad.used, 0x40000000));
    bad = good;
    write_be32(bad.blob + 12, FDT_STRUCTURE + 4);
    CHECK(!fdt_valid(&bad, bad.used, 0x40000000));
    bad = good;
    write_be64(bad.blob + 56, 1);
    write_be64(bad.blob + 64, 1);
    CHECK(!fdt_valid(&bad, bad.used, 0x40000000));
    bad = good;
    write_be32(bad.blob + bad.reg - 8, UINT32_MAX);
    CHECK(!fdt_valid(&bad, bad.used, 0x40000000));
    bad = good;
    write_be64(bad.blob + bad.reg, UINT64_MAX - 32);
    CHECK(!fdt_valid(&bad, bad.used, 0x40000000));
    /* With a supplied map, only the DTB's explicit reservations are relevant.
     * Neither even a bad /memory reg nor a disabled node changes this list. */
    struct boot_ranges reservations = {0};
    CHECK(virt_fdt_reservations(&reservations, bad.blob, bad.used));
    CHECK(reservations.count == 1 && span(&reservations, 0, 0x40101000, 0x40102000));
    CHECK(!virt_fdt_reservations(&reservations, good.blob, good.used + 1));
    bad = make_fdt(true, false);
    CHECK(!virt_fdt_reservations(&reservations, bad.blob, bad.used));
    bad = good;
    write_be32(bad.blob + bad.structure_end - 4, 4);
    CHECK(!fdt_valid(&bad, bad.used, 0x40000000));
}

int main(void)
{
    test_ranges();
    test_handoff();
    test_e820();
    test_fdt();
    puts("Portable kernel handoff and bounded boot map readers: PASS");
    return 0;
}
