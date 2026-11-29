#include "boot_sources.h"

/* Fixed early console for the tested virt-11.1 profile, not a board probe. */
enum {
    FDT_BASE = 0x40000000,
    PL011_BASE = 0x09000000,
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

static volatile uint32_t *uart(unsigned int offset)
{
    return (volatile uint32_t *)(uintptr_t)(PL011_BASE + offset);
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
    if (image <= FDT_BASE ||
        !virt_fdt_read(&handoff, (const unsigned char *)(uintptr_t)FDT_BASE,
                       image - FDT_BASE, FDT_BASE)) {
        boot_fail("DTB input");
    }
    if (!boot_range_add(&handoff.live, image, (uintptr_t)__image_end)) {
        boot_fail("virt startup reservations");
    }
    kernel_main(&handoff);
}
