; text_graphics_guest.asm - a guest that changes video modes with and
; without the BIOS, as a boot sector.
;
; Used by text_graphics_smoke.py (Carrier Detect fork work items F13 and F27).
;
;   g  mode 13h's registers written directly, as a display driver does: the
;      BIOS mode byte (0040:0049) stays 3
;   t  mode 3's registers written directly
;   b  INT 10h mode 13h
;   c  INT 10h mode 3
;   f  the graphics controller set up to load a font into plane 2, which text
;      programs do while the card stays in a text mode; `t` ends it
;   s  "SCROLLED" written in the second line of the memory at B8000h + 8000,
;      the card's start address moved there and its cursor put on the S, by
;      the registers: the BIOS isn't told, as Linux's console doesn't. The
;      row offset is doubled, as some cards are left with
;
; Each key is answered with the letter at 0040:00F0 (the intra-application
; area) once it is done. The screen says "TEXTGFX READY".
;
; Build: nasm -f bin -o guest.bin text_graphics_guest.asm (512 bytes).

        bits    16
        org     7C00h

start:
        xor     ax, ax
        mov     ds, ax
        mov     ss, ax
        mov     sp, 7C00h
        cld
        call    bios3
.key:
        xor     ah, ah
        int     16h
        push    ax
        mov     si, regs13
        cmp     al, 'g'
        je      .regs
        mov     si, regs3
        cmp     al, 't'
        je      .regs
        cmp     al, 'b'
        je      .bios13
        cmp     al, 'c'
        je      .bios3
        cmp     al, 's'
        je      .scroll
        cmp     al, 'f'
        jne     .done
        mov     dx, 3CEh
        mov     ax, 0204h               ; read plane 2
        out     dx, ax
        mov     ax, 0005h               ; no odd/even
        out     dx, ax
        mov     ax, 0406h               ; A0000h, 64 KB, still a text mode
        out     dx, ax
        jmp     .done
.regs:
        call    setregs
        jmp     .done
.scroll:
        mov     ax, 0B800h
        mov     es, ax
        mov     di, 8000 + 160
        mov     si, moved
        mov     cx, 8
.char:  lodsb
        stosb
        mov     al, 1Eh
        stosb
        loop    .char
        mov     dx, 3D4h
        mov     cx, 5
        mov     si, start4000
.crtc:  lodsw
        out     dx, ax
        loop    .crtc
        jmp     .done
.bios13:
        mov     ax, 0013h
        int     10h
        jmp     .done
.bios3:
        call    bios3
.done:
        pop     ax
        mov     [4F0h], al
        jmp     .key

bios3:
        mov     ax, 0003h
        int     10h
        mov     si, banner
.print:
        lodsb
        test    al, al
        jz      .ret
        mov     ah, 0Eh
        xor     bx, bx
        int     10h
        jmp     .print
.ret:
        ret

; SI: misc output, 4 sequencer registers from 1, 25 CRTC, 9 graphics
; controller, 21 attribute controller.
setregs:
        cli
        mov     dx, 3C2h
        lodsb
        out     dx, al
        mov     dl, 0C4h
        mov     bx, 0401h               ; 4 registers from index 1
        call    indexed
        mov     dl, 0D4h
        mov     ax, 0E11h               ; unlock CRTC 0 to 7
        out     dx, ax
        mov     bx, 1900h
        call    indexed
        mov     dl, 0CEh
        mov     bx, 0900h
        call    indexed
        mov     dl, 0DAh
        in      al, dx                  ; attribute flip-flop to index
        mov     dl, 0C0h
        mov     bx, 1500h
.attr:
        mov     al, bl
        out     dx, al
        lodsb
        out     dx, al
        inc     bl
        dec     bh
        jnz     .attr
        mov     al, 20h                 ; the palette back to the screen
        out     dx, al
        sti
        ret

; BH registers from index BL, port DX.
indexed:
        mov     al, bl
        out     dx, al
        inc     dx
        lodsb
        out     dx, al
        dec     dx
        inc     bl
        dec     bh
        jnz     indexed
        ret

banner: db      "TEXTGFX READY", 0
moved:  db      "SCROLLED"
start4000:                              ; CRTC 0Ch to 0Fh: 4000, 4080; 13h: twice 80
        db      0Ch, 0Fh, 0Dh, 0A0h, 0Eh, 0Fh, 0Fh, 0F0h, 13h, 50h

regs3:  db      67h
        db      00h, 03h, 00h, 02h
        db      5Fh, 4Fh, 50h, 82h, 55h, 81h, 0BFh, 1Fh, 00h, 4Fh, 0Dh, 0Eh
        db      00h, 00h, 00h, 00h, 9Ch, 8Eh, 8Fh, 28h, 1Fh, 96h, 0B9h, 0A3h, 0FFh
        db      00h, 00h, 00h, 00h, 00h, 10h, 0Eh, 00h, 0FFh
        db      00h, 01h, 02h, 03h, 04h, 05h, 14h, 07h, 38h, 39h, 3Ah, 3Bh
        db      3Ch, 3Dh, 3Eh, 3Fh, 0Ch, 00h, 0Fh, 08h, 00h
regs13: db      63h
        db      01h, 0Fh, 00h, 0Eh
        db      5Fh, 4Fh, 50h, 82h, 54h, 80h, 0BFh, 1Fh, 00h, 41h, 00h, 00h
        db      00h, 00h, 00h, 00h, 9Ch, 8Eh, 8Fh, 28h, 40h, 96h, 0B9h, 0A3h, 0FFh
        db      00h, 00h, 00h, 00h, 00h, 40h, 05h, 0Fh, 0FFh
        db      00h, 01h, 02h, 03h, 04h, 05h, 06h, 07h, 08h, 09h, 0Ah, 0Bh
        db      0Ch, 0Dh, 0Eh, 0Fh, 41h, 00h, 0Fh, 00h, 00h

        times   510 - ($ - $$) db 0
        dw      0AA55h
