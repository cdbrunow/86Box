; pccard_guest.asm - a guest that does port and memory accesses it is asked to,
; as a boot sector.
;
; Used by pccard_smoke.py (Carrier Detect fork work item F17), which holds the
; drivers: the PC Card controller, a 3C589D and an APA-1460.
;
; The test writes a list at 0000:9010, its length at 9002h and then 1 at 9000h.
; The guest does the list and writes 2 at 9000h. An entry is six bytes:
;   +0  word  1 = out byte, 2 = out word, 3 = in byte, 4 = in word,
;             5 = read byte at D000:addr, 6 = write byte there
;   +2  word  the port, or the address
;   +4  word  what to write, or what was read
;
; Build: nasm -f bin -o guest.bin pccard_guest.asm (512 bytes).

        bits    16
        org     7C00h

GO      equ     9000h
COUNT   equ     9002h
LIST    equ     9010h

start:  xor     ax, ax
        mov     ds, ax
        mov     ss, ax
        mov     sp, 7C00h
        mov     [GO], ax
        mov     ax, 0D000h
        mov     es, ax
        cld
        mov     si, banner
.print: lodsb
        test    al, al
        jz      idle
        mov     ah, 0Eh
        mov     bx, 0007h
        int     10h
        jmp     .print

idle:   cmp     byte [GO], 1
        jne     idle
        mov     cx, [COUNT]
        mov     si, LIST
next:   jcxz    done
        mov     bl, [si]
        mov     dx, [si + 2]
        mov     di, dx
        mov     ax, [si + 4]
        dec     bl
        jz      .outb
        dec     bl
        jz      .outw
        dec     bl
        jz      .inb
        dec     bl
        jz      .inw
        dec     bl
        jz      .read
        mov     [es:di], al
        jmp     .end
.outb:  out     dx, al
        jmp     .end
.outw:  out     dx, ax
        jmp     .end
.read:  mov     al, [es:di]
        jmp     .byte
.inb:   in      al, dx
.byte:  xor     ah, ah
        jmp     .keep
.inw:   in      ax, dx
.keep:  mov     [si + 4], ax
.end:   add     si, 6
        dec     cx
        jmp     next
done:   mov     byte [GO], 2
        jmp     idle

banner  db      "PCCARD READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h
