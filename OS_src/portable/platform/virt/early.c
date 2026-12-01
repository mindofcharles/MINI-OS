#include "aarch64_boot.h"
#include "boot_sources.h"
#include "layout.h"
#ifdef PORTABLE_TEST_STORAGE
#include "pci.h"
#endif

/* Fixed early console for the tested virt-11.1 profile, not a board probe. */
enum {
    UART_DATA = 0x00,
    UART_FLAGS = 0x18,
    UART_INTEGER_DIVISOR = 0x24,
    UART_FRACTIONAL_DIVISOR = 0x28,
    UART_LINE_CONTROL = 0x2c,
    UART_CONTROL = 0x30,
    UART_INTERRUPT_MASK = 0x38,
    UART_INTERRUPT_CLEAR = 0x44,
    SERIAL_POLL_LIMIT = 100000
};

static struct boot_info handoff;
extern unsigned char KERNEL_LIMIT[];

static volatile uint32_t *uart(unsigned int offset)
{
    return (volatile uint32_t *)(uintptr_t)(VIRT_PL011_BASE + offset);
}

static void console_init(void)
{
    *uart(UART_CONTROL) = 0;
    *uart(UART_INTERRUPT_MASK) = 0;
    *uart(UART_INTERRUPT_CLEAR) = 0x7ff;
    *uart(UART_INTEGER_DIVISOR) = 13;
    *uart(UART_FRACTIONAL_DIVISOR) = 1;
    *uart(UART_LINE_CONTROL) = 0x70;   /* 8N1 with FIFO. */
    *uart(UART_CONTROL) = 0x101;       /* UARTEN and TXE. */
}

void platform_putc(char ch)
{
    for (unsigned int i = 0; i < SERIAL_POLL_LIMIT; ++i) {
        if ((*uart(UART_FLAGS) & 0x20) == 0) {
            *uart(UART_DATA) = (unsigned char)ch;
            return;
        }
    }
}

_Noreturn void platform_start(void)
{
    const uintptr_t image = (uintptr_t)__image_start;

    console_init();
    boot_puts("MINI_OS_PORTABLE: aarch64 virt entry\n");
    if (image <= VIRT_RAM_BASE ||
        !virt_fdt_read(&handoff, (const unsigned char *)(uintptr_t)VIRT_RAM_BASE,
                       image - VIRT_RAM_BASE, VIRT_RAM_BASE)) {
        boot_fail("DTB input");
    }
    if (!boot_range_add(&handoff.live, image, (uintptr_t)__image_end)) {
        boot_fail("virt startup reservations");
    }
    kernel_main(&handoff);
}

/* Both pinned virt profiles provide RAM in this window before C entry. No
 * dereference is justified by the metadata in the incoming record alone. */
static bool disk_readable(struct boot_range range)
{
    return range.begin < range.end && range.begin >= VIRT_RAM_BASE && range.end <= VIRT_BOOT_READ_END &&
           (range.end <= (uintptr_t)__image_start || range.begin >= (uintptr_t)KERNEL_LIMIT);
}

static bool image_owned(const struct boot_ranges *live)
{
    for (size_t i = 0; i < live->count; ++i) {
        if (live->items[i].begin <= (uintptr_t)__image_start &&
            (uintptr_t)__image_end <= live->items[i].end) {
            return true;
        }
    }
    return false;
}

_Noreturn void virt_start_handoff(uint64_t physical)
{
    struct boot_range dtb;
    struct boot_ranges usable;

    console_init();
    boot_puts("MINI_OS_PORTABLE: aarch64 virt disk entry\n");
    if (physical > UINT64_MAX - AARCH64_BOOT_PAGE_BYTES ||
        !disk_readable((struct boot_range){physical, physical + AARCH64_BOOT_PAGE_BYTES}) ||
        !aarch64_boot_record_read(&handoff, &dtb, (const unsigned char *)(uintptr_t)physical,
                                  AARCH64_BOOT_PAGE_BYTES, physical)) {
        boot_fail("AArch64 boot record");
    }
    if (!image_owned(&handoff.live)) {
        boot_fail("AArch64 image ownership");
    }
    if (!disk_readable(dtb) ||
        !virt_fdt_reservations(&handoff.reserved, (const unsigned char *)(uintptr_t)dtb.begin,
                              (size_t)(dtb.end - dtb.begin)) ||
        !boot_usable_ranges(&handoff, &usable) || usable.count == 0) {
        boot_fail("AArch64 DTB input");
    }
#ifdef PORTABLE_TEST_STORAGE
    virt_storage_set_dtb(dtb);
#endif
    kernel_main(&handoff);
}
