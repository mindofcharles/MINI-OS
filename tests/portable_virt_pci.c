#include "pci.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "portable virt PCI test line %d: %s\n", __LINE__, #condition); \
    exit(1); \
} } while (0)

enum { STRUCTURE = 56, BEGIN = 1, END_NODE = 2, PROP = 3, END = 9, BAR_BYTES = 16384 };

struct fixture {
    unsigned char blob[2048], strings[512];
    size_t size, strings_size, end_token;
    size_t root_cells, compatible, compatible_end, reg, buses, ranges, device_cells;
};

enum mode { HIGH, LOW, NO_HOST, NESTED, DISABLED, DUPLICATE, DUP_PROPERTY, NO_COHERENCE,
            NONCOHERENT, MAPPED_DMA, WITH_IOMMU, OTHER_DOMAIN };

static void put32(unsigned char *out, uint32_t value)
{
    for (size_t i = 4; i != 0;) {
        out[--i] = (unsigned char)value;
        value >>= 8;
    }
}

static void put64(unsigned char *out, uint64_t value)
{
    put32(out, (uint32_t)(value >> 32));
    put32(out + 4, (uint32_t)value);
}

static void word(struct fixture *f, uint32_t value)
{
    CHECK(sizeof(f->blob) - f->size >= 4);
    put32(f->blob + f->size, value);
    f->size += 4;
}

static size_t append(struct fixture *f, const void *data, size_t bytes)
{
    const size_t start = f->size;
    const size_t padded = (bytes + 3) & ~(size_t)3;
    CHECK(padded <= sizeof(f->blob) - start);
    if (bytes != 0) {
        memcpy(f->blob + start, data, bytes);
    }
    f->size += padded;
    return start;
}

static void node(struct fixture *f, const char *name)
{
    word(f, BEGIN);
    append(f, name, strlen(name) + 1);
}

static size_t property(struct fixture *f, const char *name, const void *data, size_t bytes)
{
    const size_t n = strlen(name) + 1;
    CHECK(n <= sizeof(f->strings) - f->strings_size);
    memcpy(f->strings + f->strings_size, name, n);
    word(f, PROP);
    word(f, (uint32_t)bytes);
    word(f, (uint32_t)f->strings_size);
    f->strings_size += n;
    return append(f, data, bytes);
}

static size_t cell(struct fixture *f, const char *name, uint32_t value)
{
    unsigned char data[4];
    put32(data, value);
    return property(f, name, data, sizeof(data));
}

static void range(unsigned char *out, uint32_t flags, uint64_t bus, uint64_t cpu, uint64_t size)
{
    put32(out, flags);
    put64(out + 4, bus);
    put64(out + 12, cpu);
    put64(out + 20, size);
}

static void host(struct fixture *f, enum mode mode, const char *name)
{
    static const char compatible[] = "example,host\0pci-host-ecam-generic";
    const bool high = mode != LOW;
    unsigned char reg[16], buses[8], windows[3 * 28];
    put64(reg, high ? UINT64_C(0x4010000000) : UINT64_C(0x3f000000));
    put64(reg + 8, high ? UINT64_C(0x10000000) : UINT64_C(0x01000000));
    put32(buses, 0);
    put32(buses + 4, high ? 255 : 15);
    range(windows, 0x01000000, 0, 0x3eff0000, 0x10000);
    range(windows + 28, 0x02000000, 0x20000000, 0x10000000, 0x01000000);
    range(windows + 56, 0x43000000, UINT64_C(0x100000000), UINT64_C(0x8000000000), 0x400000);

    node(f, name);
    f->compatible = property(f, "compatible", compatible, sizeof(compatible));
    f->compatible_end = f->compatible + sizeof(compatible);
    property(f, "device_type", "pci", sizeof("pci"));
    f->device_cells = cell(f, "#address-cells", 3);
    cell(f, "#size-cells", 2);
    cell(f, "linux,pci-domain", mode == OTHER_DOMAIN ? 1 : 0);
    f->reg = property(f, "reg", reg, sizeof(reg));
    f->buses = property(f, "bus-range", buses, sizeof(buses));
    f->ranges = property(f, "ranges", windows, high ? sizeof(windows) : 2 * 28);
    if (mode == DUP_PROPERTY) {
        property(f, "reg", reg, sizeof(reg));
    }
    if (mode != NO_COHERENCE) {
        property(f, "dma-coherent", NULL, 0);
    }
    if (mode == NONCOHERENT) {
        property(f, "dma-noncoherent", NULL, 0);
    } else if (mode == MAPPED_DMA) {
        property(f, "dma-ranges", windows, 28);
    } else if (mode == WITH_IOMMU) {
        cell(f, "iommu-map", 1);
    } else if (mode == DISABLED) {
        property(f, "status", "disabled", sizeof("disabled"));
    }
    word(f, END_NODE);
}

static struct fixture make_tree(enum mode mode)
{
    struct fixture f = {.size = STRUCTURE};
    node(&f, "");
    f.root_cells = cell(&f, "#address-cells", 2);
    cell(&f, "#size-cells", 2);
    if (mode == NESTED) {
        node(&f, "other-bus");
    }
    if (mode != NO_HOST) {
        host(&f, mode, "pcie@10000000");
    }
    if (mode == DUPLICATE) {
        host(&f, HIGH, "pcie@20000000");
    } else if (mode == NESTED) {
        word(&f, END_NODE);
    }
    word(&f, END_NODE);
    f.end_token = f.size;
    word(&f, END);
    const size_t strings_at = f.size;
    append(&f, f.strings, f.strings_size);
    put32(f.blob, UINT32_C(0xd00dfeed));
    put32(f.blob + 4, (uint32_t)f.size);
    put32(f.blob + 8, STRUCTURE);
    put32(f.blob + 12, (uint32_t)strings_at);
    put32(f.blob + 16, 40);
    put32(f.blob + 20, 17);
    put32(f.blob + 24, 16);
    put32(f.blob + 32, (uint32_t)f.strings_size);
    put32(f.blob + 36, (uint32_t)(strings_at - STRUCTURE));
    return f;
}

static void check_result(const unsigned char *data, size_t bytes, enum block_status expected)
{
    struct virt_pci_host pci = {.count = 1, .ecam = {1, 2}};
    CHECK(virt_fdt_pci(&pci, data, bytes) == expected);
    CHECK(pci.count == 0 && pci.ecam.begin == 0 && pci.ecam.end == 0);
}

static void test_windows(void)
{
    struct fixture f = make_tree(HIGH);
    struct virt_pci_host pci;
    struct boot_range cpu;
    CHECK(virt_fdt_pci(&pci, f.blob, f.size) == BLOCK_OK && pci.count == 2);
    CHECK(pci.ecam.begin == UINT64_C(0x4010000000) && pci.ecam.end == UINT64_C(0x4020000000));
    CHECK(virt_pci_translate_bar(&pci, 0x20004000, BAR_BYTES, &cpu));
    CHECK(cpu.begin == 0x10004000 && cpu.end == 0x10008000);
    CHECK(virt_pci_translate_bar(&pci, UINT64_C(0x1003fc000), BAR_BYTES, &cpu));
    CHECK(cpu.begin == UINT64_C(0x80003fc000) && cpu.end == UINT64_C(0x8000400000));
    CHECK(!virt_pci_translate_bar(&pci, UINT64_C(0x1003ff000), BAR_BYTES, &cpu));
    CHECK(cpu.begin == 0 && cpu.end == 0);
    CHECK(!virt_pci_translate_bar(&pci, 0, BAR_BYTES, &cpu));
    CHECK(!virt_pci_translate_bar(&pci, UINT64_MAX - 15, BAR_BYTES, &cpu));
    CHECK(!virt_pci_translate_bar(&pci, 0x20004000, 0, &cpu));

    f = make_tree(LOW);
    CHECK(virt_fdt_pci(&pci, f.blob, f.size) == BLOCK_OK && pci.count == 1);
    CHECK(pci.ecam.begin == 0x3f000000 && pci.ecam.end == 0x40000000);
    CHECK(!virt_pci_translate_bar(&pci, UINT64_C(0x100000000), BAR_BYTES, &cpu));
}

static void test_bad_inputs(void)
{
    const struct fixture good = make_tree(HIGH);
    check_result(NULL, good.size, BLOCK_UNSUPPORTED);
    for (size_t i = 0; i < good.size; ++i) {
        check_result(good.blob, i, BLOCK_UNSUPPORTED);
    }
    for (enum mode m = NO_HOST; m <= OTHER_DOMAIN; ++m) {
        const struct fixture f = make_tree(m);
        check_result(f.blob, f.size, m <= DISABLED ? BLOCK_UNAVAILABLE : BLOCK_UNSUPPORTED);
    }
    const struct { size_t offset; uint32_t value; } invalid[] = {
        {4, 40}, {8, 44 + 1}, {12, STRUCTURE - 4}, {32, UINT32_MAX}, {36, UINT32_MAX},
        {good.root_cells, 1}, {good.device_cells, 2}, {good.buses, 1}, {good.buses + 4, 256},
        {good.buses + 4, 15}, {good.reg, 0}, {good.reg + 4, 0x40000000}, {good.reg + 12, 0x1000},
        {good.reg - 8, UINT32_MAX}, {good.reg - 4, UINT32_MAX},
        {good.ranges, 0x04000000}, {good.ranges + 24, 0},
        {good.ranges + 28 + 16, 0x40000000}, {good.ranges + 28 + 24, 0x20000001}, {good.end_token, 1}
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        struct fixture f = good;
        put32(f.blob + invalid[i].offset, invalid[i].value);
        check_result(f.blob, f.size, BLOCK_UNSUPPORTED);
    }
    struct fixture f = good;
    f.blob[f.compatible_end - 1] = 'x';
    check_result(f.blob, f.size, BLOCK_UNSUPPORTED);
    f = good;
    range(f.blob + f.ranges + 56, 0x03000000, 0x20004000, UINT64_C(0x8000000000), 0x4000);
    check_result(f.blob, f.size, BLOCK_UNSUPPORTED);  /* Ambiguous PCI address. */
    f = good;
    range(f.blob + f.ranges + 56, 0x03000000, UINT64_C(0x100000000), 0x10004000, 0x4000);
    check_result(f.blob, f.size, BLOCK_UNSUPPORTED);  /* CPU alias. */
    f = good;
    put64(f.blob + f.ranges + 56 + 4, UINT64_MAX - 4095);
    check_result(f.blob, f.size, BLOCK_UNSUPPORTED);
}

int main(void)
{
    test_windows();
    test_bad_inputs();
    puts("portable virt FDT PCI tests: PASS");
    return 0;
}
