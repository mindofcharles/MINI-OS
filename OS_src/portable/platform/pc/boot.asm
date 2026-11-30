bits 16

%define PC_CONST(name, value) name equ value
%include "layout.def"
%undef PC_CONST

org PC_BOOT_SECTOR

PDPT equ PC_PML4 + 0x1000
PD   equ PC_PML4 + 0x2000

%if PC_E820_STATUS != PC_E820_COUNT + 4 || PC_E820_ENTRIES != PC_E820_STATUS + 4
    %error "E820 metadata and slots must be contiguous"
%endif
%if PC_E820_ENTRIES + PC_E820_LIMIT * PC_E820_SLOT_BYTES > PC_BOOT_STACK_BOTTOM || PC_BOOT_STACK_BOTTOM >= PC_BOOT_SECTOR
    %error "E820 storage and the temporary BIOS stack must not overlap"
%endif
%if PC_PML4 & 0xfff || PC_PAGE_TABLE_BYTES != 0x3000 || PC_PML4 < PC_BOOT_SECTOR + 512 || PC_PML4 + PC_PAGE_TABLE_BYTES > PC_LOW_MEMORY_END
    %error "three bootstrap tables must fit in aligned reserved low memory"
%endif
%if KERNEL_BASE < PC_LOW_MEMORY_END || KERNEL_BASE >= KERNEL_LIMIT || KERNEL_LIMIT != 0x400000
    %error "the kernel must fit under the bootstrap identity mapping limit"
%endif

%macro PC_GDT 0
align 8
gdt:
    dq 0
    dq 0x00cf9a000000ffff       ; 32-bit code
    dq 0x00cf92000000ffff       ; flat data
    dq 0x00af9a000000ffff       ; 64-bit code
gdt_descriptor:
    dw gdt_descriptor - gdt - 1
    dd gdt
%endmacro

%ifdef PC_DISK_BOOT
%define DISK_CONST(name, value) name equ value
%include "disk_layout.def"
%undef DISK_CONST

    jmp 0:boot_sector_start
boot_sector_start:
%endif
    cli
    cld
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, PC_BOOT_SECTOR

%ifdef PC_DISK_BOOT
%include "disk_stage1.inc"
%else
    ; The QEMU PC profile provides the fast A20 gate.
    in al, 0x92
    or al, 2
    and al, 0xfe
    out 0x92, al
%endif

    call capture_e820
%ifdef PC_DISK_BOOT
    call load_disk_kernel
%endif
    cli
    cld
    lgdt [gdt_descriptor]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp 0x08:protected_mode

capture_e820:
    mov dword [PC_E820_COUNT], 0
    mov dword [PC_E820_STATUS], 0
    xor ebx, ebx
    mov di, PC_E820_ENTRIES
.next:
    cmp dword [PC_E820_COUNT], PC_E820_LIMIT
    jae .failed
    ; A BIOS that returns 20 bytes leaves an ordinary record in this slot.
    mov dword [es:di + 20], 1
    mov eax, 0xe820
    mov ecx, PC_E820_SLOT_BYTES
    mov edx, 0x534d4150
%ifdef PC_DISK_BOOT
    push ds
    push es
    push di
    stc
%endif
    int 0x15
%ifdef PC_DISK_BOOT
    pop di
    pop es
    pop ds
    ; Disk boot writes the kernel only after an explicitly completed map.
    jc .failed
%else
    jc .carry
%endif
    cmp eax, 0x534d4150
    jne .failed
    cmp ecx, 20
    je .record
    cmp ecx, PC_E820_SLOT_BYTES
    jne .failed
.record:
    inc dword [PC_E820_COUNT]
    add di, PC_E820_SLOT_BYTES
    test ebx, ebx
    jnz .next
.complete:
    mov dword [PC_E820_STATUS], 1
.failed:
    ret
%ifndef PC_DISK_BOOT
.carry:
    cmp dword [PC_E820_COUNT], 0
    jne .complete
    ret
%endif

%ifndef PC_DISK_BOOT
PC_GDT
%endif

bits 32
protected_mode:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, PC_BOOT_SECTOR

%ifdef PC_DISK_BOOT
    mov esi, PC_DISK_BUFFER
    mov edi, KERNEL_BASE
    mov ecx, [payload_bytes]
    rep movsb
%endif

    mov edi, PC_PML4
    mov ecx, PC_PAGE_TABLE_BYTES / 4
    xor eax, eax
    rep stosd
    mov dword [PC_PML4], PDPT | 3
    mov dword [PDPT], PD | 3
    ; Two 2 MiB identity mappings cover the bootstrap and the kernel image.
    mov dword [PD], 0x000083
    mov dword [PD + 8], 0x200083

    mov eax, cr4
    or eax, 1 << 5
    mov cr4, eax
    mov eax, PC_PML4
    mov cr3, eax
    mov ecx, 0xc0000080
    rdmsr
    or eax, 1 << 8
    wrmsr
    mov eax, cr0
    or eax, 1 << 31
    mov cr0, eax
    jmp 0x18:long_mode

bits 64
long_mode:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov eax, KERNEL_BASE
    jmp rax

%ifdef PC_DISK_BOOT
%include "disk_stage2.inc"
    times PC_BOOTSTRAP_SECTORS * PC_DISK_SECTOR_BYTES - ($ - $$) db 0
%else
    times 510 - ($ - $$) db 0
    dw 0xaa55
%endif
