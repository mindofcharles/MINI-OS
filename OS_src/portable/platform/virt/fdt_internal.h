#ifndef MINI_OS_PORTABLE_VIRT_FDT_INTERNAL_H
#define MINI_OS_PORTABLE_VIRT_FDT_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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

#endif
