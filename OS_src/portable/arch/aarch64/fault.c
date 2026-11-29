#include "boot.h"

_Noreturn void aarch64_fatal_exception(uint64_t syndrome, uint64_t pc, uint64_t slot)
{
    boot_puts("MINI_OS_PORTABLE: aarch64 exception ec=");
    boot_hex((syndrome >> 26) & 0x3f);
    boot_puts(" syndrome=");
    boot_hex(syndrome);
    boot_puts(" slot=");
    boot_hex(slot);
    boot_puts(" pc=");
    boot_hex(pc);
    boot_puts("\n");
    arch_halt();
}
