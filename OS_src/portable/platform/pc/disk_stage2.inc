bits 16

PC_A20_LOW equ PC_E820_STATUS
PC_A20_HIGH equ 0x100000 + PC_A20_LOW

load_disk_kernel:
    cmp dword [PC_E820_STATUS], 1
    jne .bad_ram
    mov eax, PC_E820_COUNT
    mov edx, PC_DISK_BUFFER_END
    call disk_check_ram
    jc .bad_ram
    mov eax, PC_PML4
    mov edx, PC_PML4 + PC_PAGE_TABLE_BYTES
    call disk_check_ram
    jc .bad_ram
    ; Verify the entire link window, not a memory size supplied by the disk.
    mov eax, KERNEL_BASE
    mov edx, KERNEL_LIMIT
    call disk_check_ram
    jc .bad_ram
    mov eax, PC_A20_HIGH
    mov edx, PC_A20_HIGH + 1
    call disk_check_ram
    jc .bad_ram

    ; Read the header into the same buffer that will hold the payload.
    mov word [dap_segment], PC_DISK_BUFFER / 16
    mov cx, 1
    call disk_read
    jc .bad_read
    mov ax, PC_DISK_BUFFER / 16
    mov es, ax
    cmp dword [es:PC_DISK_MAGIC_OFF], PC_DISK_MAGIC
    jne .bad_header
    mov eax, [es:PC_DISK_BYTES_OFF]
    test eax, eax
    jz .bad_header
    cmp eax, PC_DISK_MAX_BYTES
    ja .bad_header
    mov [payload_bytes], eax
    mov edx, [es:PC_DISK_CRC_OFF]
    mov [payload_crc], edx
    xor dx, dx
    mov es, dx

    mov word [dap_segment], PC_DISK_BUFFER / 16
    add eax, PC_DISK_SECTOR_BYTES - 1
    shr eax, 9
    mov cx, ax
    call disk_read
    jc .bad_read
    call disk_check_crc
    jne .bad_crc
    cli
    call disk_check_a20
    jne .bad_a20
    mov si, msg_disk_loaded
    jmp disk_puts

.bad_ram:
    mov si, msg_bad_ram
    jmp disk_fail
.bad_read:
    mov si, msg_bad_read
    jmp disk_fail
.bad_header:
    mov si, msg_bad_header
    jmp disk_fail
.bad_crc:
    mov si, msg_bad_crc
    jmp disk_fail
.bad_a20:
    mov si, msg_bad_a20
    jmp disk_fail

; Inputs: EAX = start, EDX = exclusive end, both below 4 GiB.
; Require one covering usable E820 entry and no overlapping reservation.
disk_check_ram:
    mov ebp, eax
    mov esi, edx
    mov cx, [PC_E820_COUNT]
    mov di, PC_E820_ENTRIES
    mov byte [ram_covered], 0
.next:
    cmp dword [di + 4], 0
    jne .skip
    mov eax, [di]
    cmp eax, esi
    jae .skip
    mov edx, [di + 8]
    mov ebx, [di + 12]
    test ebx, ebx
    jnz .nonempty
    test edx, edx
    jz .skip
.nonempty:
    add edx, eax
    adc ebx, 0
    jc .invalid
    test ebx, ebx
    jnz .overlap
    cmp edx, ebp
    jbe .skip
.overlap:
    cmp dword [di + 16], 1
    jne .invalid
    cmp dword [di + 20], 1
    jne .invalid
    cmp eax, ebp
    ja .skip
    test ebx, ebx
    jnz .covers
    cmp edx, esi
    jb .skip
.covers:
    mov byte [ram_covered], 1
.skip:
    add di, PC_E820_SLOT_BYTES
    loop .next
    cmp byte [ram_covered], 1
    ret
.invalid:
    stc
    ret

; Reflected CRC-32/ISO-HDLC over the initialized bytes, not sector padding.
disk_check_crc:
    mov ax, PC_DISK_BUFFER / 16
    mov es, ax
    xor si, si
    mov ecx, [payload_bytes]
    mov eax, -1
.byte:
    xor al, [es:si]
    inc si
    mov bl, 8
.bit:
    shr eax, 1
    jnc .next
    xor eax, 0xedb88320
.next:
    dec bl
    jnz .bit
    dec ecx
    jnz .byte
    not eax
    xor dx, dx
    mov es, dx
    cmp eax, [payload_crc]
    ret

disk_check_a20:
    in al, 0x92
    or al, 2
    and al, 0xfe
    out 0x92, al
    ; Both probe bytes were checked against E820. Restore them even on alias.
    mov ax, 0xffff
    mov es, ax
    mov di, PC_A20_HIGH - 0xffff0
    mov al, [PC_A20_LOW]
    mov ah, [es:di]
    mov byte [PC_A20_LOW], 0
    mov byte [es:di], 0xff
    cmp byte [PC_A20_LOW], 0
    mov [es:di], ah
    mov [PC_A20_LOW], al
    mov ax, 0                   ; Restore ES without changing the alias comparison.
    mov es, ax
    ret

align 4
payload_bytes: dd 0
payload_crc: dd 0
ram_covered: db 0
msg_disk_loaded: db "MINI_OS_PC_DISK: loaded", 13, 10, 0
msg_bad_ram: db "RAM layout", 13, 10, 0
msg_bad_read: db "kernel read", 13, 10, 0
msg_bad_header: db "kernel header", 13, 10, 0
msg_bad_crc: db "kernel checksum", 13, 10, 0
msg_bad_a20: db "A20", 13, 10, 0
