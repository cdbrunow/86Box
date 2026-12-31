; net_latch_guest.asm - an NE2000 that sends and receives, as a boot sector.
;
; Used by net_latch_smoke.py (Carrier Detect fork work item F3).
;
;   - The NE2000 at 300h is set up by writing its registers directly: byte
;     DMA, receive ring in pages 46h to 7Fh, transmit page 40h, broadcasts
;     accepted, no interrupts; everything is polled.
;   - Each `s` typed sends one 64-byte broadcast frame and prints `s`.
;   - Each time the ring has moved on, its frames are dropped (BNRY is
;     brought up to CURR) and `r` is printed.
;
; Once the card runs it prints "NETLATCH READY".
;
; Build: nasm -f bin -o guest.bin net_latch_guest.asm (512 bytes).

        bits    16
        org     7C00h

NIC     equ     300h
CR      equ     NIC + 0
DATA    equ     NIC + 10h
RESET   equ     NIC + 1Fh

TXPAGE  equ     40h
RXFIRST equ     46h
RXSTOP  equ     80h
FRAME   equ     64

start:
        cli
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 7C00h
        sti
        cld

        mov     dx, RESET               ; read then write resets the card
        in      al, dx
        out     dx, al

        ; Register, value pairs up to a 0FFh.
        mov     si, setup
.next:
        lodsb
        cmp     al, 0FFh
        je      .frame
        xor     ah, ah
        mov     dx, NIC
        add     dx, ax
        lodsb
        out     dx, al
        jmp     .next

.frame:
        ; The remote DMA is set up for the transmit page: write the frame.
        mov     si, frame
        mov     cx, FRAME
        mov     dx, DATA
.copy:
        lodsb
        out     dx, al
        loop    .copy

        mov     si, banner
.print:
        lodsb
        test    al, al
        jz      main_loop
        call    putc
        jmp     .print

main_loop:
        ; Has the card received anything?
        mov     dx, CR
        mov     al, 62h                 ; page 1, started
        out     dx, al
        mov     dx, NIC + 7             ; CURR
        in      al, dx
        mov     bl, al
        mov     dx, CR
        mov     al, 22h                 ; page 0, started
        out     dx, al
        cmp     bl, [curr]
        je      .key
        mov     [curr], bl
        mov     al, bl                  ; BNRY = CURR - 1, inside the ring
        dec     al
        cmp     al, RXFIRST
        jae     .bnry
        mov     al, RXSTOP - 1
.bnry:
        mov     dx, NIC + 3
        out     dx, al
        mov     al, 'r'
        call    putc

.key:
        mov     ah, 01h                 ; key waiting? ZF set if none
        int     16h
        jz      main_loop
        xor     ah, ah
        int     16h
        cmp     al, 's'
        jne     main_loop
        mov     dx, CR
        mov     al, 26h                 ; page 0, started, transmit
        out     dx, al
        call    puts_s
        jmp     main_loop

; Write AL (or, from puts_s, an `s`) with BIOS teletype output, page 0.
puts_s:
        mov     al, 's'
putc:
        push    bx
        mov     ah, 0Eh
        mov     bx, 0007h
        int     10h
        pop     bx
        ret

setup   db      00h, 21h                ; page 0, stopped
        db      0Eh, 48h                ; DCR: byte DMA, no loopback
        db      0Ah, FRAME              ; RBCR0, RBCR1: the frame's length
        db      0Bh, 0
        db      0Ch, 04h                ; RCR: broadcasts
        db      0Dh, 00h                ; TCR: normal
        db      01h, RXFIRST            ; PSTART
        db      02h, RXSTOP             ; PSTOP
        db      03h, RXFIRST            ; BNRY
        db      04h, TXPAGE             ; TPSR
        db      05h, FRAME              ; TBCR0, TBCR1
        db      06h, 0
        db      07h, 0FFh               ; ISR: clear
        db      0Fh, 00h                ; IMR: no interrupts
        db      00h, 61h                ; page 1, stopped
        db      07h, RXFIRST + 1        ; CURR
        db      00h, 22h                ; page 0, started
        db      08h, 00h                ; RSAR0, RSAR1: the transmit page
        db      09h, TXPAGE
        db      00h, 12h                ; remote write, started
        db      0FFh

curr    db      RXFIRST + 1

frame   times 6 db 0FFh                 ; to everyone
        db      02h, 0, 0, 0, 0, 01h    ; from a local address
        db      88h, 0B5h               ; local experimental EtherType
        times   FRAME - ($ - frame) db 5Ah

banner  db      "NETLATCH READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h
