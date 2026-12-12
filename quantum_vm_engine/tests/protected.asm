; protected.asm - enters 32-bit protected mode and runs 32-bit code (stage 2, step 3).
; Real mode sets up a GDT, loads CR0.PE, and far-jumps into a 32-bit code segment.
; Pass: prints "PROTECTED OK" on port 0xE9 and exits 0 on port 0x501. Fail: exits 1 (or 2).
bits 16
org 0x7C00

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7000
    lgdt [gdtr]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp 0x08:pm                     ; far jump loads the 32-bit code segment

bits 32
pm:
    mov ax, 0x10                    ; 32-bit data segment
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, 0x7000
    mov eax, 0x12345678
    mov [0x600], eax                ; 32-bit store through DS
    mov ebx, [0x600]
    cmp ebx, 0x12345678
    jne fail
    mov esi, msg
.p:
    lodsb
    test al, al
    jz .done
    out 0xE9, al
    jmp .p
.done:
    mov al, 0
    mov dx, 0x501
    out dx, al
    hlt
fail:
    mov al, 'F'
    out 0xE9, al
    mov al, 1
    mov dx, 0x501
    out dx, al
    hlt

msg: db 'PROTECTED OK', 13, 10, 0

; GDT: null, 32-bit code (base 0, limit 4 GB), 32-bit data (base 0, limit 4 GB)
align 8
gdt:
    dq 0
    dq 0x00CF9A000000FFFF
    dq 0x00CF92000000FFFF
gdt_end:
gdtr:
    dw gdt_end - gdt - 1
    dd gdt
