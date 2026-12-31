; hdd_health_guest.asm - a guest that asks its BIOS for hard disk sectors, as
; DOS does, as a boot sector.
;
; Used by hdd_health_smoke.py (Carrier Detect fork work item F26).
;
; The test fills in the request at 0000:9000 and writes `go` last:
;   +0  byte  1 = do it; 0 when it is done
;   +1  byte  the BIOS function (int 13h's AH): 0 reset, 2 read, 3 write,
;             4 verify
;   +2  byte  sectors
;   +3  byte  sector, from 1, and the cylinder's top two bits
;   +4  byte  cylinder
;   +5  byte  head
; and finds
;   +6  byte  the status the BIOS gave (AH), 0 when it went well
;   +7  byte  1 when the BIOS set carry
; Data is at 2000:0000. The disk is 80h.
;
; Build: nasm -f bin -o guest.bin hdd_health_guest.asm (512 bytes).

        bits    16
        org     7C00h

GO      equ     9000h
DATASEG equ     2000h

start:
        xor     ax, ax
        mov     ds, ax
        mov     ss, ax
        mov     sp, 7C00h
        cld
        mov     [GO], ax
        mov     ax, 0003h
        int     10h
        mov     si, banner
.print: lodsb
        test    al, al
        jz      idle
        mov     ah, 0Eh
        mov     bx, 0007h
        int     10h
        jmp     .print

idle:   cmp     byte [GO], 0
        je      idle
        mov     ax, DATASEG
        mov     es, ax
        xor     bx, bx
        mov     ah, [GO + 1]
        mov     al, [GO + 2]
        mov     cl, [GO + 3]
        mov     ch, [GO + 4]
        mov     dh, [GO + 5]
        mov     dl, 80h
        int     13h
        mov     al, 0
        adc     al, 0
        xchg    al, ah
        mov     [GO + 6], ax
        mov     byte [GO], 0
        jmp     idle

banner  db      "HDDHEALTH READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h
