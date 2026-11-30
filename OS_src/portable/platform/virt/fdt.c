#include "boot_sources.h"

enum {
    FDT_HEADER_SIZE = 40,
    FDT_BEGIN_NODE = 1,
    FDT_END_NODE = 2,
    FDT_PROP = 3,
    FDT_NOP = 4,
    FDT_END = 9,
    FDT_DEPTH_LIMIT = 64,
    FDT_NAME_LIMIT = 127
};

struct cursor {
    const unsigned char *next;
    const unsigned char *end;
};

static uint32_t big32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t big64(const unsigned char *p)
{
    return ((uint64_t)big32(p) << 32) | big32(p + 4);
}

static bool word(struct cursor *c, uint32_t *value)
{
    if (c->end - c->next < 4) {
        return false;
    }
    *value = big32(c->next);
    c->next += 4;
    return true;
}

static bool padded(struct cursor *c, size_t length)
{
    const size_t remaining = (size_t)(c->end - c->next);
    const size_t padding = (4 - length % 4) % 4;

    if (length > remaining || padding > remaining - length) {
        return false;
    }
    c->next += length + padding;
    return true;
}

static bool string_length(const unsigned char *text, size_t span, size_t *length)
{
    for (size_t i = 0; i < span; ++i) {
        if (text[i] == 0) {
            *length = i;
            return true;
        }
    }
    return false;
}

static bool name_length(const unsigned char *text, size_t span, size_t *length)
{
    return string_length(text, span < FDT_NAME_LIMIT + 1 ? span : FDT_NAME_LIMIT + 1, length);
}

static bool string_is(const unsigned char *text, size_t length, const char *expected)
{
    for (size_t i = 0; i < length; ++i) {
        if (expected[i] == '\0' || text[i] != (unsigned char)expected[i]) {
            return false;
        }
    }
    return expected[length] == '\0';
}

static bool node_is(const unsigned char *text, size_t length, const char *expected)
{
    size_t prefix = 0;
    while (prefix < length && text[prefix] != '@') {
        ++prefix;
    }
    return string_is(text, prefix, expected);
}

static bool memory_ranges(struct boot_ranges *ram, const unsigned char *reg, size_t length,
                          unsigned int address_cells, unsigned int size_cells)
{
    if (reg == NULL || address_cells == 0 || size_cells == 0) {
        return false;
    }
    const size_t stride = (address_cells + size_cells) * 4;
    if (length == 0 || length % stride != 0) {
        return false;
    }
    for (size_t i = 0; i < length; i += stride) {
        const unsigned char *base = reg + i;
        const unsigned char *size = base + address_cells * 4;
        const uint64_t address = address_cells == 2 ? big64(base) : big32(base);
        const uint64_t bytes = size_cells == 2 ? big64(size) : big32(size);
        if (bytes != 0 && !boot_range_add_size(ram, address, bytes)) {
            return false;
        }
    }
    return true;
}

static bool read_tree(struct boot_ranges *ram, struct boot_ranges *reserved, struct cursor c,
                      const unsigned char *strings, size_t strings_size)
{
    unsigned int depth = 0, address_cells = 0, size_cells = 0;
    bool root_seen = false, root_has_children = false;
    bool memory_node = false, memory_type = false, memory_disabled = false;
    bool status_seen = false;
    const unsigned char *reg = NULL;
    size_t reg_size = 0;
    uint32_t token;

    while (word(&c, &token)) {
        if (token == FDT_BEGIN_NODE) {
            const unsigned char *name = c.next;
            size_t length;
            if (depth == FDT_DEPTH_LIMIT || (depth == 2 && memory_node) ||
                !name_length(name, (size_t)(c.end - c.next), &length) ||
                !padded(&c, length + 1)) {
                return false;
            }
            if (depth == 0) {
                if (root_seen || length != 0) {
                    return false;
                }
                root_seen = true;
            } else if (length == 0) {
                return false;
            }
            ++depth;
            if (depth == 2) {
                root_has_children = true;
                if (node_is(name, length, "reserved-memory")) {
                    /* This reader supports the header reservation block only. */
                    return false;
                }
                memory_node = ram != NULL && node_is(name, length, "memory");
                memory_type = false;
                memory_disabled = false;
                status_seen = false;
                reg = NULL;
                reg_size = 0;
            }
        } else if (token == FDT_END_NODE) {
            if (depth == 0) {
                return false;
            }
            if (depth == 2 && memory_node &&
                (!memory_type || !memory_ranges(memory_disabled ? reserved : ram,
                                                 reg, reg_size, address_cells, size_cells))) {
                return false;
            }
            --depth;
        } else if (token == FDT_PROP) {
            uint32_t size, name_offset;
            size_t key_length;
            if (depth == 0 || !word(&c, &size) || !word(&c, &name_offset) ||
                name_offset >= strings_size ||
                !name_length(strings + name_offset, strings_size - name_offset, &key_length) ||
                key_length == 0) {
                return false;
            }
            const unsigned char *name = strings + name_offset;
            const unsigned char *value = c.next;
            if (!padded(&c, size)) {
                return false;
            }
            if (depth == 1) {
                unsigned int *cells = NULL;
                if (root_has_children) {
                    return false;
                }
                if (ram != NULL && string_is(name, key_length, "#address-cells")) {
                    cells = &address_cells;
                } else if (ram != NULL && string_is(name, key_length, "#size-cells")) {
                    cells = &size_cells;
                }
                if (cells != NULL) {
                    if (*cells != 0 || size != 4 || big32(value) < 1 || big32(value) > 2) {
                        return false;
                    }
                    *cells = big32(value);
                }
            } else if (depth == 2 && memory_node) {
                if (string_is(name, key_length, "reg")) {
                    if (reg != NULL) {
                        return false;
                    }
                    reg = value;
                    reg_size = size;
                } else if (string_is(name, key_length, "device_type")) {
                    if (memory_type || size != 7 || value[6] != 0 || !string_is(value, 6, "memory")) {
                        return false;
                    }
                    memory_type = true;
                } else if (string_is(name, key_length, "status")) {
                    size_t length;
                    if (status_seen || !name_length(value, size, &length) || length + 1 != size) {
                        return false;
                    }
                    status_seen = true;
                    memory_disabled = !string_is(value, length, "okay");
                }
            }
        } else if (token == FDT_END) {
            return root_seen && depth == 0 && c.next == c.end && (ram == NULL || ram->count != 0);
        } else if (token != FDT_NOP) {
            return false;
        }
    }
    return false;
}

static bool read_reservations(struct boot_ranges *reserved, const unsigned char *p, size_t bytes)
{
    for (size_t i = 0; bytes >= 16; ++i) {
        const uint64_t start = big64(p);
        const uint64_t length = big64(p + 8);
        if (start == 0 && length == 0) {
            return true;
        }
        if (i == BOOT_RANGE_CAPACITY || !boot_range_add_size(reserved, start, length)) {
            return false;
        }
        p += 16;
        bytes -= 16;
    }
    return false;
}

static bool decode_fdt(struct boot_ranges *ram, struct boot_ranges *reserved,
                       const unsigned char *blob, size_t accessible, size_t *decoded_bytes)
{
    if (!blob || accessible < FDT_HEADER_SIZE || big32(blob) != UINT32_C(0xd00dfeed)) {
        return false;
    }
    const size_t total = big32(blob + 4);
    const size_t structure = big32(blob + 8);
    const size_t strings = big32(blob + 12);
    const size_t reserve = big32(blob + 16);
    const size_t strings_size = big32(blob + 32);
    const size_t structure_size = big32(blob + 36);

    if (total < FDT_HEADER_SIZE || total > accessible ||
        big32(blob + 20) != 17 || big32(blob + 24) != 16 ||
        reserve < FDT_HEADER_SIZE || reserve % 8 != 0 || reserve > structure ||
        structure % 4 != 0 || structure > total || structure_size > total - structure ||
        strings < structure + structure_size || strings > total || strings_size > total - strings) {
        return false;
    }
    if (!read_reservations(reserved, blob + reserve, structure - reserve) ||
        !read_tree(ram, reserved, (struct cursor){blob + structure, blob + structure + structure_size},
                   blob + strings, strings_size)) {
        return false;
    }
    *decoded_bytes = total;
    return true;
}

bool virt_fdt_read(struct boot_info *info, const unsigned char *blob,
                   size_t accessible, uint64_t physical)
{
    size_t length;
    return decode_fdt(&info->ram, &info->reserved, blob, accessible, &length) &&
           boot_range_add_size(&info->live, physical, length);
}

bool virt_fdt_reservations(struct boot_ranges *reserved, const unsigned char *blob, size_t bytes)
{
    size_t length;
    return decode_fdt(NULL, reserved, blob, bytes, &length) && length == bytes;
}
