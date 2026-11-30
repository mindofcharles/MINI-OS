; Sector 0 loads the rest of this binary at its assembled address.
PC_STAGE2_BASE equ PC_BOOT_SECTOR + PC_DISK_SECTOR_BYTES
PC_BOOTSTRAP_END equ PC_BOOT_SECTOR + PC_BOOTSTRAP_SECTORS * PC_DISK_SECTOR_BYTES
PC_DISK_BUFFER_END equ PC_DISK_BUFFER + PC_DISK_MAX_BYTES
PC_EDD_INFO_BYTES equ 26
PC_COM1 equ 0x3f8

%if PC_DISK_SECTOR_BYTES != 512 || PC_BOOTSTRAP_SECTORS < 2
    %error "the PC disk bootstrap requires a boot sector and a second stage"
%endif
%if PC_BOOTSTRAP_END > 0x10000 || PC_DISK_BUFFER < PC_BOOTSTRAP_END || PC_DISK_BUFFER_END > PC_PML4
    %error "disk bootstrap storage must not overlap the staging buffer or page tables"
%endif
%if PC_STAGE2_BASE % PC_DISK_SECTOR_BYTES || PC_DISK_BUFFER % PC_DISK_SECTOR_BYTES || PC_DISK_MAX_BYTES % PC_DISK_SECTOR_BYTES || PC_DISK_MAX_BYTES < PC_DISK_SECTOR_BYTES || PC_DISK_MAX_BYTES > 0x10000
    %error "disk transfers must fit within the aligned staging range and a 16-bit offset"
%endif
%if PC_DISK_MAX_BYTES > KERNEL_LIMIT - KERNEL_BASE
    %error "any accepted disk payload must fit inside the verified link window"
%endif

    mov [boot_drive], dl
    sti
    call disk_console_init

    ; Check conventional memory before writing the second stage there.
    push ds
    push es
    int 0x12
    pop es
    pop ds
    cmp ax, (PC_BOOTSTRAP_END + 1023) / 1024
    jb .failed

    mov bx, 0x55aa
    mov ah, 0x41
    call edd_call
    jc .failed
    cmp bx, 0xaa55
    jne .failed
    test cx, 1
    jz .failed

    mov si, edd_info
    mov ah, 0x48
    call edd_call
    jc .failed
    cmp word [edd_info], PC_EDD_INFO_BYTES
    jb .failed
    cmp word [edd_sector_bytes], PC_DISK_SECTOR_BYTES
    jne .failed

    mov cx, PC_BOOTSTRAP_SECTORS - 1
    call disk_read
    jc .failed
    jmp disk_stage2
.failed:
    mov si, msg_stage1_failed
    jmp disk_fail

; AH selects the BIOS service. Preserve the segment bases and return its carry.
edd_call:
    mov dl, [boot_drive]
    push ds
    push es
    stc
    int 0x13
    pop es
    pop ds
    ret

; CX is nonzero. Read one 512-byte sector at a time, updating the packet.
; The caller has already checked the complete destination span in RAM.
disk_read:
    movzx eax, cx
    add eax, [dap_lba]
    jc .failed
    cmp dword [edd_sectors + 4], 0
    jne .next
    cmp eax, [edd_sectors]
    ja .failed
.next:
    mov word [dap_count], 1
    mov si, dap
    mov ah, 0x42
    push cx
    call edd_call
    pop cx
    jc .failed
    cmp word [dap_count], 1
    jne .failed
    inc dword [dap_lba]
    add word [dap_segment], PC_DISK_SECTOR_BYTES / 16
    loop .next
    clc
    ret
.failed:
    stc
    ret

disk_console_init:
    mov dx, PC_COM1 + 3
    mov al, 3
    out dx, al
    mov dx, PC_COM1 + 1
    xor al, al
    out dx, al
    mov dx, PC_COM1 + 3
    mov al, 0x80
    out dx, al
    mov dx, PC_COM1
    mov al, 1
    out dx, al
    inc dx
    xor al, al
    out dx, al
    mov dx, PC_COM1 + 3
    mov al, 3
    out dx, al
    ret

disk_fail:
    cli
    push si
    mov si, msg_disk_failed
    call disk_puts
    pop si
    call disk_puts
.stop:
    hlt
    jmp .stop

disk_puts:
    cld
.next:
    lodsb
    test al, al
    jz .drain
    mov ah, al
    mov dx, PC_COM1 + 5
    xor cx, cx
.poll:
    in al, dx
    test al, 0x20
    jnz .write
    loop .poll
    ret
.write:
    mov dx, PC_COM1
    mov al, ah
    out dx, al
    jmp .next
.drain:
    ; Leave no pending output for the kernel's subsequent UART initialization.
    mov dx, PC_COM1 + 5
    xor cx, cx
.wait:
    in al, dx
    test al, 0x40
    jnz .done
    loop .wait
.done:
    ret

align 4
dap: db 0x10, 0
dap_count: dw 0
    dw 0                       ; Destination offset within the segment.
dap_segment: dw PC_STAGE2_BASE / 16
dap_lba: dq 1
edd_info: dw PC_EDD_INFO_BYTES
    times 14 db 0
edd_sectors: dq 0
edd_sector_bytes: dw 0
boot_drive: db 0
msg_disk_failed: db "MINI_OS_PC_DISK: failed: ", 0
msg_stage1_failed: db "bootstrap", 13, 10, 0

; The kernel still uses this GDT. Keep it in the reserved boot sector.
PC_GDT
    times PC_DISK_SECTOR_BYTES - 2 - ($ - $$) db 0
    dw 0xaa55
disk_stage2:
