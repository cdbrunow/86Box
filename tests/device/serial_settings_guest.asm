; serial_settings_guest.asm - a guest that looks for UARTs and their IRQs, as
; a boot sector.
;
; Used by serial_settings_smoke.py (Carrier Detect fork work item F19).
;
; For each address of `ports` it leaves four bytes, from 8000h on:
;
;   +0  1 if a UART with a scratch register is there, else 0
;   +1  the IRQs of the first interrupt controller that rose (request
;       register) when the UART's transmitter interrupt was turned on
;   +2  the same of the second controller
;   +3  the byte that came back when 55h was sent, 0 if none did
;
; Then the screen says "SERSET READY".
;
; Build: nasm -f bin -o guest.bin serial_settings_guest.asm (512 bytes).

        bits    16
        org     7C00h

RESULT  equ     8000h

start:
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 7C00h
        cld
        mov     di, RESULT
        mov     cx, (ports_end - ports) * 2
        rep     stosb

        mov     si, ports
        mov     di, RESULT
.port:
        lodsw
        mov     bx, ax                  ; the UART's address
        call    look
        add     di, 4
        cmp     si, ports_end
        jb      .port

        mov     ax, 0003h
        int     10h
        mov     si, banner
.print:
        lodsb
        test    al, al
        jz      $
        mov     ah, 0Eh
        mov     bx, 0007h
        int     10h
        jmp     .print

look:
        lea     dx, [bx + 7]            ; scratch register
        mov     al, 5Ah
        out     dx, al
        in      al, dx
        cmp     al, 5Ah
        jne     .none
        mov     al, 0A5h
        out     dx, al
        in      al, dx
        cmp     al, 0A5h
        jne     .none
        mov     byte [di], 1

        lea     dx, [bx + 3]            ; 115200 bit/s, 8N1
        mov     al, 80h
        out     dx, al
        mov     dx, bx
        mov     al, 1
        out     dx, al
        inc     dx
        xor     al, al
        out     dx, al
        inc     dx
        inc     dx
        mov     al, 03h
        out     dx, al
        inc     dx
        mov     al, 0Bh                 ; DTR, RTS, OUT2
        out     dx, al

        cli
        call    irr
        mov     cx, ax
        lea     dx, [bx + 1]
        mov     al, 02h                 ; transmitter empty
        out     dx, al
        call    irr
        not     cx
        and     ax, cx
        mov     [di + 1], ax
        xor     al, al
        out     dx, al
        inc     dx
        in      al, dx                  ; IIR
        sti

        call    receive                 ; whatever is there already
        call    receive
        mov     dx, bx
        mov     al, 55h
        out     dx, al
        call    receive
        mov     [di + 3], al
.none:
        ret

; Both interrupt controllers' request registers: AL the first, AH the second.
irr:
        mov     al, 0Ah
        out     0A0h, al
        out     20h, al
        jmp     $ + 2
        in      al, 0A0h
        mov     ah, al
        in      al, 20h
        ret

; The next byte received, or 0 after a while.
receive:
        lea     dx, [bx + 5]
        xor     cx, cx
.wait:
        in      al, dx
        test    al, 01h
        jnz     .got
        loop    .wait
        xor     al, al
        ret
.got:
        mov     dx, bx
        in      al, dx
        ret

ports   dw      3F8h, 2F8h, 3E8h, 2E8h, 2F0h, 3E0h, 2E0h
        dw      280h, 288h, 290h, 298h
ports_end:

banner  db      "SERSET READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h
