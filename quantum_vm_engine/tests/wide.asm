; wide.asm - 32-bit operand and address tests for Quantum VM Engine (stage 2).
; Runs in real mode. NASM adds the 0x66 (operand size) and 0x67 (address size) prefixes
; for the 32-bit forms used here. Same failure protocol as core.asm.
bits 16
org 0x7C00

%assign T 0

%macro CHECK_EAX 1
    %assign T T+1
    cmp eax, %1
    je %%ok
    mov byte [0x500], T
    jmp fail
%%ok:
%endmacro

%macro CHECK_REG32 2
    %assign T T+1
    cmp %1, %2
    je %%ok
    mov byte [0x500], T
    jmp fail
%%ok:
%endmacro

; CHECK_FLAGS32 mask, value: (EFLAGS & mask) must equal value. Use right after the instruction.
%macro CHECK_FLAGS32 2
    %assign T T+1
    pushfd
    pop ebx
    and ebx, %1
    cmp ebx, %2
    je %%ok
    mov byte [0x500], T
    jmp fail
%%ok:
%endmacro

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7000
    cld

    ; ---- 32-bit add and sub ----
    mov eax, 0x12345678
    CHECK_EAX 0x12345678
    add eax, 0x88888888
    CHECK_EAX 0x9ABCDF00
    mov eax, 0x7FFFFFFF
    add eax, 1
    CHECK_FLAGS32 0x800, 0x800       ; signed overflow (OF)
    CHECK_EAX 0x80000000
    mov eax, 0
    sub eax, 1
    CHECK_EAX 0xFFFFFFFF

    ; ---- writing 16 and 8 bits keeps the upper part of the register ----
    mov eax, 0xAAAA0000
    mov ax, 0x1234
    CHECK_EAX 0xAAAA1234
    mov eax, 0x11223344
    mov ah, 0x55
    CHECK_EAX 0x11225544

    ; ---- shifts ----
    mov eax, 0x80000001
    shl eax, 1
    CHECK_FLAGS32 0x1, 0x1           ; the bit shifted out goes to CF
    CHECK_EAX 2

    ; ---- multiply and divide ----
    mov eax, 0x10000
    mov ecx, 0x10000
    mul ecx
    CHECK_REG32 edx, 1
    CHECK_EAX 0
    mov edx, 1
    mov eax, 0
    mov ecx, 2
    div ecx
    CHECK_EAX 0x80000000
    CHECK_REG32 edx, 0
    mov eax, 0xFFFFFFF6              ; -10
    cdq
    mov ecx, 3
    idiv ecx
    CHECK_EAX 0xFFFFFFFD             ; -3
    CHECK_REG32 edx, 0xFFFFFFFF      ; remainder -1

    ; ---- sign and zero extension into 32 bits ----
    mov byte [0x600], 0x80
    movzx eax, byte [0x600]
    CHECK_EAX 0x80
    movsx eax, byte [0x600]
    CHECK_EAX 0xFFFFFF80

    ; ---- 32-bit addressing: base + displacement, and base + index*scale + displacement ----
    mov ebx, 0x600
    mov dword [ebx+4], 0xDEADBEEF
    mov eax, [ebx+4]
    CHECK_EAX 0xDEADBEEF
    mov dword [0x628], 0x11223344
    mov esi, 0x610
    mov ecx, 2
    mov eax, [esi+ecx*4+0x10]
    CHECK_EAX 0x11223344
    mov ebx, 0x100
    mov ecx, 3
    lea eax, [ebx+ecx*2+8]
    CHECK_EAX 0x10E

    ; ---- 32-bit push and pop ----
    mov eax, 0xCAFEBABE
    push eax
    xor eax, eax
    pop ebx
    CHECK_REG32 ebx, 0xCAFEBABE

    ; ---- string copy of one dword ----
    mov dword [0x640], 0x0BADF00D
    mov si, 0x640
    mov di, 0x660
    mov cx, 1
    rep movsd
    mov eax, [0x660]
    CHECK_EAX 0x0BADF00D

    ; ---- success ----
    mov si, msg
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
    mov al, [0x500]
    mov dx, 0x501
    out dx, al
    hlt

msg: db 'WIDE OK', 13, 10, 0
