#include "boot.h"
#ifdef PORTABLE_TEST_STORAGE
#include "storage.h"
#endif

static volatile uint32_t data_sample = UINT32_C(0xc170da7a);
#ifdef PORTABLE_TEST_EXCEPTION
_Static_assert(PORTABLE_TEST_BSS > 1 && PORTABLE_TEST_BSS <= UINT32_MAX,
               "BSS prefill must differ from zero and the initial readback");
volatile uint32_t bss_sample;
/* Keep the readback outside the BSS span. An omitted prefill leaves this at 1. */
volatile uint32_t bss_prefill_readback = UINT32_C(1);
#else
static volatile uint32_t bss_sample;
#endif

void boot_puts(const char *text)
{
    while (*text != '\0') {
        if (*text == '\n') {
            platform_putc('\r');
        }
        platform_putc(*text++);
    }
}

void boot_hex(uint64_t value)
{
    static const char digits[] = "0123456789abcdef";

    boot_puts("0x");
    for (unsigned int shift = 64; shift != 0;) {
        shift -= 4;
        platform_putc(digits[(value >> shift) & 15]);
    }
}

_Noreturn void boot_fail(const char *reason)
{
    boot_puts("MINI_OS_PORTABLE: boot failed: ");
    boot_puts(reason);
    boot_puts("\n");
    arch_halt();
}

_Noreturn void kernel_main(const struct boot_info *info)
{
    volatile uint32_t stack_sample = UINT32_C(0xc017);
    const uintptr_t address = (uintptr_t)&stack_sample;
    struct boot_ranges available;

    if (data_sample != UINT32_C(0xc170da7a) || bss_sample != 0 ||
        stack_sample != UINT32_C(0xc017) || address < (uintptr_t)__boot_stack_bottom ||
        address >= (uintptr_t)__boot_stack_top) {
        boot_fail("C entry state");
    }
    boot_puts("MINI_OS_PORTABLE: C entry OK\n");

    if (!boot_usable_ranges(info, &available) || available.count == 0) {
        boot_fail("physical memory handoff");
    }
    boot_puts("MINI_OS_PORTABLE: memory handoff OK\n");
    for (size_t i = 0; i < available.count; ++i) {
        boot_puts("MINI_OS_PORTABLE: usable ");
        boot_hex(available.items[i].begin);
        boot_puts(" ");
        boot_hex(available.items[i].end);
        boot_puts("\n");
    }

#ifdef PORTABLE_TEST_EXCEPTION
    if (bss_prefill_readback != (uint32_t)PORTABLE_TEST_BSS) {
        boot_fail("BSS prefill setup");
    }
    boot_puts("MINI_OS_PORTABLE: BSS clear OK\n");
    boot_puts("MINI_OS_PORTABLE: exception test\n");
    arch_test_exception();
    boot_fail("exception test returned");
#else
#ifdef PORTABLE_TEST_STORAGE
    storage_probe(info);
#endif
    boot_puts("MINI_OS_PORTABLE: boot OK\n");
    arch_halt();
#endif
}
