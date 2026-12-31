; tape_rate_guest.asm - a guest that times a floppy tape drive's step pulses
; and bytes at two data rates, as a boot sector and the sectors after it.
;
; Used by tape_rate_smoke.py (Carrier Detect fork work item F22).
;
; The tape drive is unit 1. After clearing the drive's power-on error and
; starting the tape, for 500 kbps and then 1 Mbps the guest reads the first 32 KB
; of the tape several times, and then sends bursts of step pulses, a number the
; drive ignores as a command, with the shortest step rate (SPECIFY 0Fh). The
; reads come first because the emulated controller takes a new rate from its
; CCR with a command that moves data, and not with a seek.
;
; Results, from 0000:0600:
;   +0  byte  1 while it runs, 2 when it is done, 0FFh when a command timed out
;   +1  byte  where it is: 0 starting the tape, then the CCR's rate code, plus
;             80h once the reads are done
;   +4, +8    dwords, BIOS timer ticks the reads and the pulses took, 500 kbps
;   +12, +16  the same at 1 Mbps
;   +20, +22  words, the sum of the 32 KB's words as read at each rate
;
; Build: nasm -f bin -o guest.bin tape_rate_guest.asm (1024 bytes).

        bits    16
        org     7C00h

RESULT  equ     0600h
BUFSEG  equ     2000h
BURSTS  equ     16              ; tape_rate_smoke.py has these three too
PULSES  equ     100
READS   equ     8
LIMIT   equ     36              ; two seconds of ticks

REPORT_NEXT_BIT equ 2           ; QIC-117 commands
REPORT_ERROR    equ 7
FORWARD         equ 10

start:
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 7C00h
        cld
        mov     ax, 0201h       ; the second sector
        mov     bx, 7E00h
        mov     cx, 0002h
        xor     dh, dh
        int     13h
        jc      start
        mov     ax, 0003h
        int     10h
        xor     ax, ax
        mov     di, RESULT
        mov     cx, 16
        rep     stosw
        mov     byte [RESULT], 1
        mov     si, banner
.print: lodsb
        test    al, al
        jz      .begin
        mov     ah, 0Eh
        mov     bx, 0007h
        int     10h
        jmp     .print

.begin: mov     byte [440h], 0FFh       ; the BIOS leaves the motors alone
        mov     dx, 3F2h
        mov     al, 2Dh                 ; unit 1, its motor, DMA on
        out     dx, al
        xor     al, al
        call    rate
        mov     al, 120                 ; room to step both ways from here
        call    qic

        mov     al, REPORT_ERROR        ; clears the power-on error
        call    qic
        mov     cx, 17                  ; 16 bits and the closing one
.bit:   push    cx
        mov     al, REPORT_NEXT_BIT
        call    qic
        pop     cx
        loop    .bit
        mov     al, FORWARD
        call    qic

        mov     bp, RESULT + 4
        mov     di, RESULT + 20
        xor     al, al
        call    measure
        mov     al, 3
        call    measure
        mov     byte [RESULT], 2
        jmp     $

; Measure at the CCR's rate code al.
measure:
        mov     [RESULT + 1], al
        call    rate
        mov     byte [440h], 0FFh
        call    sync
        push    eax
        mov     cx, READS
.read:  push    cx
        call    read
        pop     cx
        loop    .read
        call    store
        or      byte [RESULT + 1], 80h
        mov     byte [440h], 0FFh

        call    sync
        push    eax
        mov     cx, BURSTS
.burst: push    cx
        mov     al, PULSES
        call    step
        pop     cx
        loop    .burst
        call    store

        push    ds
        mov     ax, BUFSEG
        mov     ds, ax
        xor     si, si
        xor     bx, bx
        mov     cx, 4000h
.sum:   lodsw
        add     bx, ax
        loop    .sum
        pop     ds
        mov     [di], bx
        inc     di
        inc     di
        ret

; The ticks since the count under the return address, into [bp].
store:  pop     bx
        pop     ecx
        mov     eax, [46Ch]
        sub     eax, ecx
        mov     [bp], eax
        add     bp, 4
        jmp     bx

; ---------------------------------------------------------------------------

        times   510 - ($ - $$) db 0
        dw      0AA55h

; Wait for a timer tick; eax = the count.
sync:   sti
        mov     eax, [46Ch]
.wait:  cmp     eax, [46Ch]
        je      .wait
        mov     eax, [46Ch]
        ret

; Set the controller to rate code al, with the shortest step rate.
rate:   mov     dx, 3F7h
        out     dx, al
        mov     si, specify
        mov     cx, 3
        jmp     send

; Send the drive a QIC-117 command: that many pulses, then a pause.
qic:    call    step
        call    sync
        jmp     sync

; Step al cylinders, one way and then the other, and wait for the end of it.
step:   neg     byte [forward]
        js      .back
        add     [cylinder], al
        jmp     .send
.back:  sub     [cylinder], al
.send:  and     byte [43Eh], 7Fh
        mov     si, seek
        mov     cx, 3
        call    send
        call    interrupt
        mov     si, sense
        mov     cx, 1
        call    send
        mov     cx, 2
        jmp     result

; Read 32 sectors of 1 KB from the start of the tape.
read:   mov     al, 6                   ; DMA channel 2, to 20000h
        out     0Ah, al
        out     0Ch, al
        mov     al, 46h
        out     0Bh, al
        xor     al, al
        out     04h, al
        out     04h, al
        mov     al, BUFSEG >> 12
        out     81h, al
        mov     al, 0FFh
        out     05h, al
        mov     al, 7Fh
        out     05h, al
        mov     al, 2
        out     0Ah, al
        and     byte [43Eh], 7Fh
        mov     si, readcmd
        mov     cx, 9
        call    send
        call    interrupt
        mov     cx, 7
        jmp     result

; Send cx bytes from ds:si to the controller.
send:   mov     dx, 3F4h
.ready: in      al, dx
        and     al, 0C0h
        cmp     al, 80h
        jne     .ready
        inc     dx
        lodsb
        out     dx, al
        loop    send
        ret

; Take cx bytes of result from it.
result: mov     dx, 3F4h
.ready: in      al, dx
        and     al, 0C0h
        cmp     al, 0C0h
        jne     .ready
        inc     dx
        in      al, dx
        loop    result
        ret

; Wait for IRQ 6, whose BIOS handler sets bit 7 of 0040:003E.
interrupt:
        sti
        mov     eax, [46Ch]
        add     eax, LIMIT
.wait:  test    byte [43Eh], 80h
        jnz     .end
        cmp     eax, [46Ch]
        jns     .wait
        mov     byte [RESULT], 0FFh
        jmp     $
.end:   ret

forward  db     -1
specify  db     03h, 0F1h, 02h
sense    db     08h
seek     db     0Fh, 1
cylinder db     0
readcmd  db     46h, 1, 0, 0, 1, 3, 128, 1Bh, 0FFh
banner   db     "TAPERATE READY", 13, 10, 0

        times   1024 - ($ - $$) db 0
