ENTRY(_start)

PHDRS
{
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = KERNEL_BASE;
    __image_start = .;

    .text : { KEEP(*(.text.entry)) *(.text .text.*) } :text
    .rodata : { *(.rodata .rodata.*) } :text

    . = ALIGN(4096);
    .data : { *(.data .data.*) } :data
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(16);
        __bss_end = .;
    } :data
    .boot_stack (NOLOAD) : ALIGN(4096) {
        __boot_stack_bottom = .;
        . += 16384;
        __boot_stack_top = .;
    } :data
    __image_end = .;

    .symtab 0 : { *(.symtab) }
    .strtab 0 : { *(.strtab) }
    .shstrtab 0 : { *(.shstrtab) }
    /DISCARD/ : { *(.comment .note.GNU-stack .llvm_addrsig) }
}

ASSERT(_start == KERNEL_BASE, "portable kernel entry moved away from the load base")
ASSERT((__boot_stack_top & 4095) == 0, "portable kernel stack reservation is not page aligned")
ASSERT(__image_end <= KERNEL_LIMIT, "portable kernel exceeds its startup layout")
