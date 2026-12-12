; char_modem_dial_term.asm - a dumb terminal on COM1, as a floppy boot sector.
;
; Used by char_modem_dial_smoke.py to drive the emulated Hayes modem
; (char_modem) from inside a guest: the script types AT commands with
; automation `key` requests and reads the modem's answers off the text
; screen with `text`.
;
;   - COM1 (3F8h) is set to 9600 baud 8N1, DTR, RTS and OUT2 on (MCR 0Bh),
;     interrupts off; everything is polled.
;   - A key read with INT 16h goes out on COM1 as its ASCII code.
;     Esc is not sent: it clears the screen (INT 10h mode 3), so the script
;     can start each case on an empty screen.
;   - A byte from COM1 is written with INT 10h teletype (AH=0Eh), which
;     handles CR, LF and backspace itself. NUL and BEL are dropped.
;
; Once COM1 is set up it prints "CDTERM READY" so the script knows the
; terminal runs.
;
; Build: nasm -f bin -o term.bin char_modem_dial_term.asm (512 bytes).

        bits    16
        org     7C00h

COM1    equ     3F8h
RBR     equ     COM1 + 0        ; receive buffer (DLAB 0)
THR     equ     COM1 + 0        ; transmit holding (DLAB 0)
DLL     equ     COM1 + 0        ; divisor low (DLAB 1)
IER     equ     COM1 + 1        ; interrupt enable (DLAB 0)
DLM     equ     COM1 + 1        ; divisor high (DLAB 1)
LCR     equ     COM1 + 3
MCR     equ     COM1 + 4
LSR     equ     COM1 + 5

start:
        cli
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 7C00h
        sti

        call    clear_screen

        ; 9600 baud: divisor 115200 / 9600 = 12.
        mov     dx, LCR
        mov     al, 80h                 ; DLAB on
        out     dx, al
        mov     dx, DLL
        mov     al, 12
        out     dx, al
        mov     dx, DLM
        xor     al, al
        out     dx, al
        mov     dx, LCR
        mov     al, 03h                 ; 8 data bits, no parity, 1 stop, DLAB off
        out     dx, al
        mov     dx, IER
        xor     al, al                  ; no UART interrupts
        out     dx, al
        mov     dx, MCR
        mov     al, 0Bh                 ; DTR, RTS, OUT2
        out     dx, al
        mov     dx, RBR                 ; drop anything already received
        in      al, dx

        mov     si, banner
.print:
        lodsb
        test    al, al
        jz      main_loop
        call    putc
        jmp     .print

main_loop:
        ; A byte from the modem goes to the screen.
        mov     dx, LSR
        in      al, dx
        test    al, 01h                 ; data ready
        jz      .key
        mov     dx, RBR
        in      al, dx
        test    al, al                  ; NUL: nothing to show
        jz      .key
        cmp     al, 07h                 ; BEL: no beeps
        je      .key
        call    putc

.key:
        ; A key goes to the modem.
        mov     ah, 01h                 ; key waiting? ZF set if none
        int     16h
        jz      main_loop
        xor     ah, ah                  ; take it
        int     16h
        cmp     al, 1Bh                 ; Esc clears the screen
        jne     .send
        call    clear_screen
        jmp     main_loop
.send:
        test    al, al                  ; extended key with no ASCII code
        jz      main_loop
        mov     bl, al
        mov     dx, LSR
.wait_thr:
        in      al, dx
        test    al, 20h                 ; transmit holding register empty
        jz      .wait_thr
        mov     dx, THR
        mov     al, bl
        out     dx, al
        jmp     main_loop

; Write AL to the screen with BIOS teletype output, page 0.
putc:
        push    bx
        mov     ah, 0Eh
        mov     bx, 0007h
        int     10h
        pop     bx
        ret

; Set 80x25 colour text mode, which clears the screen and homes the cursor.
clear_screen:
        mov     ax, 0003h
        int     10h
        ret

banner  db      "CDTERM READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h
