#include "boot_sources.h"

#define PC_CONST(name, value) enum { name = value };
#include "layout.def"
#undef PC_CONST

enum { COM1 = 0x3f8, SERIAL_POLL_LIMIT = 100000 };

static struct boot_info handoff;

static void port_write(uint16_t port, unsigned char value)
{
    __asm__ volatile("outb %0, %w1" : : "a"(value), "Nd"(port) : "memory");
}

static unsigned char port_read(uint16_t port)
{
    unsigned char value;
    __asm__ volatile("inb %w1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

static void console_init(void)
{
    port_write(COM1 + 3, 3);    /* Clear DLAB before setting IER. */
    port_write(COM1 + 1, 0);
    port_write(COM1 + 3, 0x80);
    port_write(COM1, 1);
    port_write(COM1 + 1, 0);
    port_write(COM1 + 3, 3);    /* 8N1. */
    port_write(COM1 + 2, 0x07);
}

void platform_putc(char ch)
{
    for (unsigned int i = 0; i < SERIAL_POLL_LIMIT; ++i) {
        if ((port_read(COM1 + 5) & 0x20) != 0) {
            port_write(COM1, (unsigned char)ch);
            return;
        }
    }
}

_Noreturn void platform_start(void)
{
    console_init();
    boot_puts("MINI_OS_PORTABLE: x86_64 PC entry\n");
    if (*(const uint32_t *)(uintptr_t)PC_E820_STATUS != 1 ||
        !pc_e820_read(&handoff, (const unsigned char *)(uintptr_t)PC_E820_ENTRIES,
                      PC_E820_LIMIT * PC_E820_SLOT_BYTES,
                      *(const uint32_t *)(uintptr_t)PC_E820_COUNT)) {
        boot_fail("E820 input");
    }

    /* Do not offer any legacy low memory, even where E820 marks it as RAM. */
    if (!boot_range_add(&handoff.reserved, 0, PC_LOW_MEMORY_END) ||
        !boot_range_add(&handoff.live, PC_E820_COUNT,
                        PC_E820_ENTRIES + PC_E820_LIMIT * PC_E820_SLOT_BYTES) ||
        !boot_range_add(&handoff.live, PC_BOOT_STACK_BOTTOM, PC_BOOT_SECTOR + 512) ||
        !boot_range_add_size(&handoff.live, PC_PML4, PC_PAGE_TABLE_BYTES) ||
        !boot_range_add(&handoff.live, (uintptr_t)__image_start, (uintptr_t)__image_end)) {
        boot_fail("PC startup reservations");
    }
    kernel_main(&handoff);
}
