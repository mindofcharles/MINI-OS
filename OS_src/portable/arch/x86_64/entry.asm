bits 64
default rel

global _start, arch_halt, arch_test_exception
extern __bss_start, __bss_end, __boot_stack_top
extern platform_start, x86_fatal_exception
%ifdef PORTABLE_TEST_BSS
extern bss_sample, bss_prefill_readback
%endif

section .text.entry
_start:
    cli
    cld
    lea rsp, [__boot_stack_top]
    xor ebp, ebp
%ifdef PORTABLE_TEST_BSS
    ; Set the sample after ELF loading and preserve its readback in .data.
    mov dword [bss_sample], PORTABLE_TEST_BSS
    mov eax, [bss_sample]
    mov [bss_prefill_readback], eax
%endif
    lea rdi, [__bss_start]
    lea rcx, [__bss_end]
    sub rcx, rdi
    xor eax, eax
    rep stosb

    lea rdi, [idt]
    lea rsi, [exception_stubs]
    mov dx, cs
    mov ecx, 32
.exceptions:
    lodsq
    call set_gate
    loop .exceptions
    mov ecx, 256 - 32
.remaining:
    lea rax, [unexpected_vector]
    call set_gate
    loop .remaining
    lidt [idtr]
    call platform_start
    jmp arch_halt

section .text
; RAX = handler address, DX = current code selector, RDI = next gate.
set_gate:
    mov word [rdi], ax
    mov word [rdi + 2], dx
    mov word [rdi + 4], 0x8e00
    shr rax, 16
    mov word [rdi + 6], ax
    shr rax, 16
    mov dword [rdi + 8], eax
    mov dword [rdi + 12], 0
    add rdi, 16
    ret

%macro EXCEPTION 1
exception_%1:
%if %1 != 8 && %1 != 10 && %1 != 11 && %1 != 12 && %1 != 13 && %1 != 14 && %1 != 17 && %1 != 21 && %1 != 29 && %1 != 30
    push qword 0
%endif
    push qword %1
    jmp fatal_exception
%endmacro

%assign vector 0
%rep 32
    EXCEPTION %[vector]
%assign vector vector + 1
%endrep

unexpected_vector:
    push qword 0
    push qword 255
fatal_exception:
    cli
    cld
    ; Fatal bring-up diagnostics use the current valid bootstrap stack.
    pop rdi
    pop rsi
    mov rdx, [rsp]
    and rsp, -16
    call x86_fatal_exception

arch_halt:
    cli
.stop:
    hlt
    jmp .stop

arch_test_exception:
    ud2

section .rodata
align 8
exception_stubs:
%assign vector 0
%rep 32
    dq exception_%[vector]
%assign vector vector + 1
%endrep
idtr:
    dw 256 * 16 - 1
    dq idt

section .bss
alignb 16
idt: resb 256 * 16
