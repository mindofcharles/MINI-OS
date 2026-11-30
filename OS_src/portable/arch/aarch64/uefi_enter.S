    .text
    .globl efi_enter_kernel

// x0 = linked disk entry, x1 = record page, x2 = DTB, x3 = DTB page span,
// x4 = beginning of owned kernel window, x5 = exclusive end.
efi_enter_kernel:
    msr daifset, #0xf
    adr x6, .Lhandoff_vectors
    msr vbar_el1, x6
    isb

    // Identity-mapped RAM must survive the transition to uncached accesses.
    mrs x9, ctr_el0
    ubfx x9, x9, #16, #4
    mov x10, #4
    lsl x10, x10, x9
    sub x11, x10, #1

    // Include BSS and the new stack, not just the initialized image.
    mov x7, x4
    mov x8, x5
    bl .Lclean
    mov x7, x1
    add x8, x1, #4096
    bl .Lclean
    mov x7, x2
    add x8, x2, x3
    bl .Lclean
    adr x7, efi_enter_kernel
    adr x8, .Lhandoff_end
    bl .Lclean

    dsb sy
    ic iallu
    dsb sy
    isb
    mrs x6, sctlr_el1
    bic x6, x6, #1
    bic x6, x6, #4
    bic x6, x6, #0x1000
    msr sctlr_el1, x6
    isb

    // No stack or firmware calls on either side of the switch.
    mov x6, x0
    mov x0, x1
    br x6

.Lclean:
    bic x7, x7, x11
.Lcache_line:
    dc civac, x7
    add x7, x7, x10
    cmp x7, x8
    b.lo .Lcache_line
    ret

    .p2align 11
.Lhandoff_vectors:
    .rept 16
        b .Lstop
        .p2align 7
    .endr
.Lstop:
    wfi
    b .Lstop
.Lhandoff_end:
