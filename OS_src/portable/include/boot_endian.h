#ifndef MINI_OS_PORTABLE_BOOT_ENDIAN_H
#define MINI_OS_PORTABLE_BOOT_ENDIAN_H

#include <stdint.h>

static inline uint32_t boot_le32(const unsigned char *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static inline uint64_t boot_le64(const unsigned char *bytes)
{
    return (uint64_t)boot_le32(bytes) | ((uint64_t)boot_le32(bytes + 4) << 32);
}

static inline void boot_put_le32(unsigned char *bytes, uint32_t value)
{
    for (unsigned int i = 0; i < 4; ++i) {
        bytes[i] = (unsigned char)(value >> (8 * i));
    }
}

static inline void boot_put_le64(unsigned char *bytes, uint64_t value)
{
    boot_put_le32(bytes, (uint32_t)value);
    boot_put_le32(bytes + 4, (uint32_t)(value >> 32));
}

#endif
