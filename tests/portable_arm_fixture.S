#include "aarch64_boot.h"

    // Test only: QEMU places the kernel, fixtures and x0 value in RAM.
    // Reset starts here, so the test exercises the actual disk-entry veneer.
    .text
    .global _start
_start:
    ldr x1, =0x40100000
    ldr x0, [x1]
    ldr x1, =PORTABLE_ARM_IMAGE_BASE + AARCH64_DISK_ENTRY_OFFSET
    br x1
    .ltorg
