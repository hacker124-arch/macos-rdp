; core.asm - real-mode CPU tests for Quantum VM Engine (stage 1).
; Each check has a number. A failing check stores its number at 0x500 and the program
; exits with that number on port 0x501. A passing run prints "CORE OK" on port 0xE9 and exits 0.
bits 16
org 0x7C00

%assign T 0

; CHECK_AX value: AX must equal value
%macro CHECK_AX 1
    %assign T T+1
    cmp ax, %1
    je %%ok
    mov byte [0x500], T
    jmp fail
%%ok:
%endmacro

; CHECK_REG reg, value: register must equal value
%macro CHECK_REG 2
    %assign T T+1
    cmp %1, %2
    je %%ok
    mov byte [0x500], T
    jmp fail
%%ok:
%endmacro

; CHECK_FLAGS mask, value: (FLAGS & mask) must equal value. Use right after the instruction.
%macro CHECK_FLAGS 2
    %assign T T+1
    pushf
    pop bx
    and bx, %1
    cmp bx, %2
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

    ; ---- add / sub / flags ----
    mov ax, 0xFFFF
    add ax, 1
    CHECK_FLAGS 0x41, 0x41           ; CF and ZF
    CHECK_AX 0

    mov ax, 0
    sub ax, 1
    CHECK_FLAGS 0x81, 0x81           ; CF and SF
    CHECK_AX 0xFFFF

    mov ax, 0x7FFF
    add ax, 1
    CHECK_FLAGS 0x880, 0x880         ; OF and SF
    CHECK_AX 0x8000

    mov ax, 0x0080
    add al, 0x80
    CHECK_FLAGS 0x801, 0x801         ; CF and OF (8-bit)
    CHECK_AX 0

    stc
    mov ax, 1
    adc ax, 1
    CHECK_AX 3

    stc
    mov ax, 5
    sbb ax, 1
    CHECK_AX 3

    ; ---- logic ----
    stc
    mov ax, 0xF0F0
    and ax, 0x0FF0
    CHECK_FLAGS 0x801, 0             ; logic clears CF and OF
    CHECK_AX 0x00F0

    mov ax, 0x00F0
    xor ax, 0x00FF
    CHECK_AX 0x000F

    mov ax, 0x0F00
    or ax, 0x00F0
    CHECK_AX 0x0FF0

    mov ax, 0x00FF
    not ax
    CHECK_AX 0xFF00

    mov ax, 1
    neg ax
    CHECK_FLAGS 0x81, 0x81
    CHECK_AX 0xFFFF

    ; ---- inc / dec ----
    mov ax, 0x7FFF
    inc ax
    CHECK_FLAGS 0x800, 0x800         ; inc past 0x7FFF sets OF
    CHECK_AX 0x8000

    mov cx, 0
    dec cx
    CHECK_REG cx, 0xFFFF

    stc
    mov bx, 0
    inc bx
    CHECK_FLAGS 1, 1                 ; inc leaves CF alone
    CHECK_REG bx, 1

    ; ---- shifts and rotates ----
    mov ax, 0x8001
    shl ax, 1
    CHECK_FLAGS 1, 1
    CHECK_AX 0x0002

    mov ax, 0x8001
    sar ax, 1
    CHECK_FLAGS 1, 1
    CHECK_AX 0xC000

    mov ax, 0x8001
    shr ax, 1
    CHECK_AX 0x4000

    mov ax, 0x8001
    rol ax, 1
    CHECK_FLAGS 1, 1
    CHECK_AX 0x0003

    mov ax, 0x0001
    ror ax, 1
    CHECK_FLAGS 1, 1
    CHECK_AX 0x8000

    mov ax, 0x0001
    mov cl, 3
    shl ax, cl
    CHECK_AX 8

    ; ---- multiply and divide ----
    mov ax, 1000
    mov bx, 100
    mul bx
    CHECK_REG dx, 1                  ; 100000 = 0x186A0
    CHECK_AX 0x86A0

    div bx                           ; dx:ax / 100 = 1000 remainder 0
    CHECK_AX 1000
    CHECK_REG dx, 0

    mov ax, -100
    cwd
    mov bx, 7
    idiv bx                          ; -100 / 7 = -14 remainder -2
    CHECK_AX 0xFFF2
    CHECK_REG dx, 0xFFFE

    mov ax, -3
    mov bx, 5
    imul bx                          ; -15
    CHECK_AX 0xFFF1
    CHECK_REG dx, 0xFFFF

    mov al, 200
    mov cl, 2
    mul cl                           ; 400
    CHECK_AX 400

    mov al, -5
    mov cl, -3
    imul cl                          ; 15
    CHECK_AX 15

    ; ---- moves, exchange, stack ----
    mov bx, 0x1234
    push bx
    pop cx
    CHECK_REG cx, 0x1234

    mov ax, 1
    mov bx, 2
    xchg ax, bx
    CHECK_AX 2
    CHECK_REG bx, 1

    ; ---- memory addressing ----
    mov bp, 0x1000
    mov si, 0x10
    mov word [bp+si+4], 0xBEEF       ; SS:0x1014
    mov ax, [0x1014]
    CHECK_AX 0xBEEF

    mov byte [0x1020], 0x5A
    mov ax, 0
    mov al, [0x1020]
    CHECK_AX 0x5A

    lea di, [bp+si+6]
    CHECK_REG di, 0x1016

    ; ---- string operations ----
    mov di, 0x2000
    mov cx, 4
    mov al, 0x55
    rep stosb
    mov ax, 0
    mov al, [0x2003]
    CHECK_AX 0x55
    mov al, [0x2004]
    mov ah, 0
    CHECK_AX 0

    mov word [0x2100], 0x1111
    mov word [0x2102], 0x2222
    mov si, 0x2100
    mov di, 0x3000
    mov cx, 2
    rep movsw
    mov ax, [0x3002]
    CHECK_AX 0x2222

    mov di, 0x2000
    mov al, 0x55
    mov cx, 10
    repne scasb                      ; stops at the first 0x55
    CHECK_FLAGS 0x40, 0x40           ; ZF set: found
    CHECK_REG di, 0x2001

    mov si, 0x2000
    mov di, 0x2000
    cmpsb
    CHECK_FLAGS 0x40, 0x40           ; equal bytes

    mov si, 0x2100
    mov ax, 0
    lodsb
    CHECK_AX 0x11

    ; ---- loops and jumps ----
    mov cx, 5
    xor ax, ax
.loop1:
    inc ax
    loop .loop1
    CHECK_AX 5

    mov ax, -1
    cmp ax, 1                        ; -2: SF set, OF clear
    CHECK_FLAGS 0x880, 0x80

    ; ---- call and return ----
    call sub_ax
    CHECK_AX 0x77
    jmp after_sub
sub_ax:
    mov ax, 0x77
    ret
after_sub:

    ; ---- software interrupt through the IVT ----
    mov word [0x21*4], int_handler
    mov word [0x21*4+2], 0
    mov bx, 0
    int 0x21
    CHECK_REG bx, 0x42
    jmp after_int
int_handler:
    mov bx, 0x42
    iret
after_int:

    ; ---- BCD adjust ----
    mov ax, 0x0047
    aam
    CHECK_AX 0x0701                  ; 71 = 7 * 10 + 1
    aad
    CHECK_AX 0x0047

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

msg: db 'CORE OK', 13, 10, 0
