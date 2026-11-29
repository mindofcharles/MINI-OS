#include "boot_sources.h"

#define PC_CONST(name, value) enum { name = value };
#include "layout.def"
#undef PC_CONST

static uint32_t little32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t little64(const unsigned char *p)
{
    return little32(p) | ((uint64_t)little32(p + 4) << 32);
}

bool pc_e820_read(struct boot_info *info, const unsigned char *entries,
                  size_t bytes, unsigned int count)
{
    if (count == 0 || count > PC_E820_LIMIT || count > bytes / PC_E820_SLOT_BYTES) {
        return false;
    }
    for (unsigned int i = 0; i < count; ++i) {
        const unsigned char *entry = entries + i * PC_E820_SLOT_BYTES;
        const uint64_t address = little64(entry);
        const uint64_t size = little64(entry + 8);
        const uint32_t type = little32(entry + 16);
        const uint32_t attributes = little32(entry + 20);
        struct boot_ranges *set = type == 1 && attributes == 1 ? &info->ram : &info->reserved;

        if (size != 0 && !boot_range_add_size(set, address, size)) {
            return false;
        }
    }
    return info->ram.count != 0;
}
