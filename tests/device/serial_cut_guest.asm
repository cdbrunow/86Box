; serial_cut_guest.asm - a guest that sends and receives on COM1 and COM2 all
; the time, as a boot sector.
;
; Used by serial_cut_smoke.py (Carrier Detect fork work item F14).
;
; Each port is set to 9600 bit/s, 8N1, no FIFO, with DTR and RTS on. The guest
; then sends a rising count on each, reads what comes back, and keeps for each,
; 8 bytes at 8000h (COM1) and 8008h (COM2):
;
;   +0  word  bytes sent
;   +2  word  bytes received
;   +4  byte  the last byte received
;   +5  byte  the modem status register's lines (bits 4 to 7: CTS, DSR, RI, DCD)
;   +6  word  the port's address
;
; The screen says "SERCUT READY".
;
; Build: nasm -f bin -o guest.bin serial_cut_guest.asm (512 bytes).

        bits    16
        org     7C00h

STATE   equ     8000h

start:
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 7C00h
        cld
        mov     di, STATE
        mov     cx, 8
        rep     stosw
        mov     word [STATE + 6], 3F8h
        mov     word [STATE + 14], 2F8h

        mov     bx, STATE
        call    setup
        add     bx, 8
        call    setup

        mov     ax, 0003h
        int     10h
        mov     si, banner
.print:
        lodsb
        test    al, al
        jz      loop_
        mov     ah, 0Eh
        mov     bx, 0007h
        int     10h
        jmp     .print

loop_:
        mov     bx, STATE
        call    poll
        add     bx, 8
        call    poll
        jmp     loop_

setup:
        mov     dx, [bx + 6]
        add     dx, 3
        mov     al, 80h                 ; LCR: divisor latch
        out     dx, al
        sub     dx, 3
        mov     ax, 12                  ; 9600 bit/s
        out     dx, al
        inc     dx
        mov     al, ah
        out     dx, al
        add     dx, 2
        mov     al, 03h                 ; 8N1
        out     dx, al
        sub     dx, 2
        xor     al, al                  ; no interrupts
        out     dx, al
        add     dx, 3
        mov     al, 03h                 ; DTR, RTS
        out     dx, al
        ret

poll:
        mov     dx, [bx + 6]
        add     dx, 6
        in      al, dx                  ; MSR
        and     al, 0F0h
        mov     [bx + 5], al
        dec     dx
        in      al, dx                  ; LSR
        mov     ah, al
        sub     dx, 5
        test    ah, 01h
        jz      .send
        in      al, dx
        mov     [bx + 4], al
        inc     word [bx + 2]
.send:
        test    ah, 20h
        jz      .done
        mov     al, [bx]
        out     dx, al
        inc     word [bx]
.done:
        ret

banner  db      "SERCUT READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h
