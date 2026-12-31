; postcard_guest.asm - a guest that writes POST codes, as a boot sector.
;
; Used by postcard_smoke.py (Carrier Detect fork work item F15).
;
; Each key typed is written to port 80h as its ASCII code, and then to
; 0040:00F0 (the intra-application area), so the test knows it is done. The
; screen says "POSTCARD READY".
;
; Build: nasm -f bin -o guest.bin postcard_guest.asm (512 bytes).

        bits    16
        org     7C00h

start:
        xor     ax, ax
        mov     ds, ax
        mov     ss, ax
        mov     sp, 7C00h
        cld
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
        out     80h, al
        mov     [4F0h], al
        jmp     .key

banner  db      "POSTCARD READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h
