#include <stddef.h>
#include <stdint.h>

/* Volatile accesses keep the optimizer from lowering these loops to themselves. */
static void copy_forward(void *destination, const void *source, size_t count)
{
    volatile unsigned char *to = destination;
    const volatile unsigned char *from = source;

    for (size_t i = 0; i < count; ++i) {
        to[i] = from[i];
    }
}

void *memcpy(void *destination, const void *source, size_t count)
{
    copy_forward(destination, source, count);
    return destination;
}

void *memmove(void *destination, const void *source, size_t count)
{
    if ((uintptr_t)destination <= (uintptr_t)source) {
        copy_forward(destination, source, count);
        return destination;
    }

    volatile unsigned char *to = destination;
    const volatile unsigned char *from = source;
    while (count != 0) {
        --count;
        to[count] = from[count];
    }
    return destination;
}

void *memset(void *destination, int value, size_t count)
{
    volatile unsigned char *to = destination;

    for (size_t i = 0; i < count; ++i) {
        to[i] = (unsigned char)value;
    }
    return destination;
}
