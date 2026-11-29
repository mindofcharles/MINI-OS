#ifndef MINI_OS_PORTABLE_BOOT_H
#define MINI_OS_PORTABLE_BOOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { BOOT_RANGE_CAPACITY = 32 };

struct boot_range {
    uint64_t begin;
    uint64_t end;
};

/* Sorted, disjoint half-open physical intervals. Adjacent intervals merge. */
struct boot_ranges {
    size_t count;
    struct boot_range items[BOOT_RANGE_CAPACITY];
};

struct boot_info {
    struct boot_ranges ram;
    struct boot_ranges reserved;
    struct boot_ranges live;
};

bool boot_range_add(struct boot_ranges *set, uint64_t begin, uint64_t end);
bool boot_range_add_size(struct boot_ranges *set, uint64_t begin, uint64_t size);
/* The output must not alias the handoff. Failure leaves no usable ranges. */
bool boot_usable_ranges(const struct boot_info *info, struct boot_ranges *out);

extern unsigned char __image_start[], __image_end[];
extern unsigned char __boot_stack_bottom[], __boot_stack_top[];

_Noreturn void kernel_main(const struct boot_info *info);
_Noreturn void platform_start(void);
void platform_putc(char ch);
void boot_puts(const char *text);
void boot_hex(uint64_t value);
_Noreturn void boot_fail(const char *reason);
_Noreturn void arch_halt(void);
void arch_test_exception(void);

#endif
