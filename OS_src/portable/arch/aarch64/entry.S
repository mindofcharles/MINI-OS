#include "aarch64_boot.h"

    .section .text.entry,"ax",%progbits
    .global _start
    .type _start, %function
_start:
    b .Lpreload
    .size _start, .-_start

    .global aarch64_disk_entry
    .type aarch64_disk_entry, %function
aarch64_disk_entry:
    .if (aarch64_disk_entry - _start) != AARCH64_DISK_ENTRY_OFFSET
    .error "AArch64 disk entry offset changed"
    .endif
    mov x19, x0
    mov w20, #1
    b .Linitialize
    .size aarch64_disk_entry, .-aarch64_disk_entry

.Lpreload:
    mov w20, wzr
.Linitialize:
    msr daifset, #0xf
    mrs x0, CurrentEL
    cmp x0, #4
    b.ne arch_halt
    mrs x0, sctlr_el1
    tbnz x0, #0, arch_halt
    tbnz x0, #2, arch_halt
    tbnz x0, #12, arch_halt
    tbnz x0, #25, arch_halt
    msr spsel, #1
    adrp x0, __boot_stack_top
    add x0, x0, :lo12:__boot_stack_top
    mov sp, x0
    mov x29, xzr

#ifdef PORTABLE_TEST_BSS
    // Set the sample after loading and preserve its readback in .data.
    adrp x0, bss_sample
    add x0, x0, :lo12:bss_sample
    movz w1, #(PORTABLE_TEST_BSS & 0xffff)
    movk w1, #(PORTABLE_TEST_BSS >> 16), lsl #16
    str w1, [x0]
    ldr w1, [x0]
    adrp x0, bss_prefill_readback
    str w1, [x0, :lo12:bss_prefill_readback]
#endif
    adrp x0, __bss_start
    add x0, x0, :lo12:__bss_start
    adrp x1, __bss_end
    add x1, x1, :lo12:__bss_end
.Lclear:
    cmp x0, x1
    b.hs .Lready
    strb wzr, [x0], #1
    b .Lclear
.Lready:
    adrp x0, exception_vectors
    add x0, x0, :lo12:exception_vectors
    msr vbar_el1, x0
    isb
    cbz w20, .Ldirect
    mov x0, x19
    bl virt_start_handoff
    b arch_halt
.Ldirect:
    bl platform_start
    b arch_halt

    .section .text.vectors,"ax",%progbits
    .balign 2048
exception_vectors:
    .set slot, 0
    .rept 16
        mov x2, #slot
        b fatal_exception
        .balign 128
        .set slot, slot + 1
    .endr

    .text
fatal_exception:
    msr daifset, #0xf
    // Bring-up exceptions are fatal and use the current valid bootstrap stack.
    mrs x0, esr_el1
    mrs x1, elr_el1
    bl aarch64_fatal_exception

    .global arch_halt
    .type arch_halt, %function
arch_halt:
    msr daifset, #0xf
.Lstop:
    wfi
    b .Lstop
    .size arch_halt, .-arch_halt

    .global arch_test_exception
    .type arch_test_exception, %function
arch_test_exception:
    brk #0x42
    .size arch_test_exception, .-arch_test_exception
