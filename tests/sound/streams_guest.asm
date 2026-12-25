; streams_guest.asm - a guest that sounds the PC speaker and a Sound Blaster,
; as a boot sector. It keeps COM1's DTR on, which a modem needs to ring.
;
; Used by streams_smoke.py (Carrier Detect fork work item F16).
;
;   b  the PC speaker on, 1000 Hz
;   c  the PC speaker off
;   t  the Sound Blaster (220h, DMA 1) playing a 500 Hz square wave, 8 bits at
;      8000 Hz, over and over
;
; Each key is answered with the letter at 0040:00F0 (the intra-application
; area) once it is done. The screen says "STREAMS READY".
;
; Build: nasm -f bin -o guest.bin streams_guest.asm (512 bytes).

        bits    16
        org     7C00h

SB      equ     220h
WAVE    equ     8000h                   ; 256 bytes, within one DMA page

start:
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 7C00h
        cld
        mov     di, WAVE                ; 16 periods of 16 samples
        mov     bx, 16
.period:
        mov     al, 0C0h
        mov     cx, 8
        rep     stosb
        mov     al, 40h
        mov     cx, 8
        rep     stosb
        dec     bx
        jnz     .period

        mov     dx, 3FCh                ; DTR and RTS
        mov     al, 03h
        out     dx, al

        mov     ax, 0003h
        int     10h
        mov     si, banner
.print:
        lodsb
        test    al, al
        jz      .key
        mov     ah, 0Eh
        mov     bx, 0007h
        int     10h
        jmp     .print

.key:
        xor     ah, ah
        int     16h
        push    ax
        cmp     al, 'b'
        je      .beep
        cmp     al, 'c'
        je      .quiet
        cmp     al, 't'
        je      .tone
.done:
        pop     ax
        mov     [4F0h], al
        jmp     .key

.beep:
        mov     al, 0B6h
        out     43h, al
        mov     ax, 1193                ; 1193182 / 1193 = 1000 Hz
        out     42h, al
        mov     al, ah
        out     42h, al
        in      al, 61h
        or      al, 03h
        out     61h, al
        jmp     .done
.quiet:
        in      al, 61h
        and     al, 0FCh
        out     61h, al
        jmp     .done

.tone:
        call    sbreset
        mov     al, 05h                 ; mask DMA 1
        out     0Ah, al
        out     0Ch, al                 ; clear the byte pointer
        mov     al, 59h                 ; single, auto-init, from memory
        out     0Bh, al
        mov     ax, WAVE
        out     02h, al
        mov     al, ah
        out     02h, al
        xor     al, al
        out     83h, al
        mov     al, 0FFh                ; 256 bytes
        out     03h, al
        xor     al, al
        out     03h, al
        mov     al, 01h                 ; unmask it
        out     0Ah, al
        mov     si, play
.cmd:
        lodsb
        cmp     si, play_end
        ja      .done
        call    sbwrite
        jmp     .cmd

; Reset the DSP and wait for its AAh.
sbreset:
        mov     dx, SB + 6
        mov     al, 1
        out     dx, al
        xor     cx, cx
        loop    $
        xor     al, al
        out     dx, al
        mov     dx, SB + 0Eh
        mov     cx, 0FFFFh
.wait:
        in      al, dx
        test    al, 80h
        loopz   .wait
        mov     dx, SB + 0Ah
        in      al, dx
        ret

; Write AL to the DSP.
sbwrite:
        push    ax
        mov     dx, SB + 0Ch
.busy:
        in      al, dx
        test    al, 80h
        jnz     .busy
        pop     ax
        out     dx, al
        ret

play    db      0D1h                    ; speaker on
        db      40h, 83h                ; time constant: 8000 Hz
        db      48h, 0FFh, 00h          ; blocks of 256
        db      1Ch                     ; 8-bit auto-init output
play_end:

banner  db      "STREAMS READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h
