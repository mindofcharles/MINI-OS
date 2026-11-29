#include "boot.h"

_Noreturn void x86_fatal_exception(uint64_t vector, uint64_t error, uint64_t pc)
{
    boot_puts("MINI_OS_PORTABLE: x86_64 exception vector=");
    boot_hex(vector);
    boot_puts(" error=");
    boot_hex(error);
    boot_puts(" pc=");
    boot_hex(pc);
    boot_puts("\n");
    arch_halt();
}
