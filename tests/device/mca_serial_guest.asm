; mca_serial_guest.asm - a guest that looks for the eight serial ports of the
; Micro Channel, as a boot sector and the one after it.
;
; Used by mca_serial_smoke.py (Carrier Detect fork work item F24).
;
; For each of Serial 1 to 8 it leaves four bytes, from 8000h on:
;
;   +0  1 if a UART with a scratch register is there, else 0
;   +1  the IRQs of the first interrupt controller that rose (request
;       register) when the UART's transmitter interrupt was turned on
;   +2  2 if it has a FIFO, as a 16550A has, else 1; 0 without a UART
;   +3  the byte that came back when 55h was sent, 0 if none did
;
; Then it sends a byte on every port that has IRQ 3, one straight after the
; other, `1` on Serial 1 and so on, with their receiver interrupts on. From
; 8020h on is the byte that each one's interrupt brought, 0 for none, and at
; 8028h how many interrupts there were. Then the screen says "MCASER READY".
;
; Build: nasm -f bin -o guest.bin mca_serial_guest.asm (1024 bytes).

        bits    16
        org     7C00h

RESULT  equ     8000h
BROUGHT equ     8020h
COUNT   equ     8028h

start:
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 7C00h
        cld
        mov     ax, 0201h               ; the second sector
        mov     bx, 7E00h
        mov     cx, 0002h
        xor     dx, dx
        int     13h
        jc      start
        mov     di, RESULT
        mov     cx, 64
        xor     ax, ax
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

        call    shared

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

        lea     dx, [bx + 3]            ; 9600 bit/s, 8N1
        mov     al, 80h
        out     dx, al
        mov     dx, bx
        mov     al, 12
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
        not     cl
        and     al, cl
        mov     [di + 1], al
        xor     al, al
        out     dx, al
        inc     dx
        mov     al, 01h                 ; FIFO on
        out     dx, al
        in      al, dx                  ; IIR
        and     al, 0C0h
        cmp     al, 0C0h
        mov     al, 1
        jne     .kind
        inc     ax
.kind:  mov     [di + 2], al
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

; The first interrupt controller's request register.
irr:
        mov     al, 0Ah
        out     20h, al
        jmp     $ + 2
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

banner  db      "MCASER READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h

shared:
        cli
        mov     word [0Bh * 4], irq3
        mov     word [0Bh * 4 + 2], 0
        in      al, 21h
        and     al, 0F7h
        out     21h, al
        mov     al, 01h                 ; their receiver interrupts on
        call    each_enable
        xor     si, si                  ; a byte on each
.send:  call    is_irq3
        jne     .no
        mov     dx, bx
        mov     ax, si
        add     al, '1'
        out     dx, al
.no:    inc     si
        cmp     si, 8
        jb      .send
        sti
        mov     cx, [46Ch]              ; half a second
.wait:  mov     ax, [46Ch]
        sub     ax, cx
        cmp     ax, 9
        jb      .wait
        cli
        in      al, 21h
        or      al, 08h
        out     21h, al
        xor     al, al
        call    each_enable
        sti
        ret

; al to the interrupt enable register of each port on IRQ 3.
each_enable:
        mov     cl, al
        xor     si, si
.next:  call    is_irq3
        jne     .no
        lea     dx, [bx + 1]
        mov     al, cl
        out     dx, al
.no:    inc     si
        cmp     si, 8
        jb      .next
        ret

; bx = the address of port si; whether it is there and has IRQ 3.
is_irq3:
        mov     bx, si
        shl     bx, 1
        shl     bx, 1
        cmp     word [bx + RESULT], 0801h
        pushf
        mov     bx, si
        shl     bx, 1
        mov     bx, [bx + ports]
        popf
        ret

irq3:
        push    ds
        push    ax
        push    bx
        push    dx
        push    si
        xor     ax, ax
        mov     ds, ax
        inc     word [COUNT]
.again: xor     si, si                  ; until none of them has anything
        xor     ah, ah
.next:  call    is_irq3
        jne     .no
        lea     dx, [bx + 5]
        in      al, dx
        test    al, 01h
        jz      .no
        mov     dx, bx
        in      al, dx
        mov     [si + BROUGHT], al
        mov     ah, 1
.no:    inc     si
        cmp     si, 8
        jb      .next
        test    ah, ah
        jnz     .again
        mov     al, 20h
        out     20h, al
        pop     si
        pop     dx
        pop     bx
        pop     ax
        pop     ds
        iret

ports   dw      3F8h, 2F8h, 3220h, 3228h, 4220h, 4228h, 5220h, 5228h
ports_end:

        times   1024 - ($ - $$) db 0
