; hdd_attach_guest.asm - a guest that sends the SCSI commands it is asked to,
; by the card's own means and not by its BIOS, as a boot sector and the two
; sectors after it.
;
; Used by hdd_attach_smoke.py (Carrier Detect fork work item F23), which writes
; the card into the image: an AHA-1542CF, an AHA-1640 (both at 330h) or IBM's
; PS/2 SCSI card (at 3540h).
;
; The test fills in the request at 0000:9000 and writes `go` last:
;   +0  byte  1 = once, 2 = again and again until +1 is 1; 0 when it is done
;   +1  byte  stop
;   +2  byte  SCSI id
;   +3  byte  the CDB's length
;   +4  word  bytes of data, 0 or up to 0FE00h, to or from 2000:0000
;   +6  word  what a disk's data must begin with, in an endless request
;   +8        the CDB, up to 12 bytes; in an endless request READ (10), whose
;             block goes from 0 to 255 and round again
; and finds from 0000:9020:
;   +0  dword commands sent since the request began
;   +4  dword those that ended well
;   +8  dword those that nothing answered
;   +12 dword those that ended well with the wrong data
;   +16 byte  how the last one ended: 0 well, 1 nothing answered, 2 by a check
;             condition, 0FFh in another way
;   +17 byte  the card's own word for it
;   +18       18 bytes of sense, after a check condition
;
; Build: nasm -f bin -o guest.bin hdd_attach_guest.asm (1536 bytes).

        bits    16
        org     7C00h

GO      equ     9000h
STOP    equ     9001h
ID      equ     9002h
CDBLEN  equ     9003h
LENGTH  equ     9004h
WORD0   equ     9006h
CDB     equ     9008h

SENT    equ     9020h
GOOD    equ     9024h
NOBODY  equ     9028h
WRONG   equ     902Ch
HOW     equ     9030h
WHY     equ     9031h
SENSE   equ     9032h

DATASEG equ     2000h
MBOX    equ     0700h           ; one mailbox out, one in
CCB     equ     0710h
HA      equ     330h            ; status and control, then data, interrupt
SCB     equ     0800h           ; IBM's control block
TSB     equ     0900h           ; and its status block
IBM     equ     3540h           ; command, attention +4, control +5, interrupt +6, status +7
DEV     equ     2               ; the IBM card's name for the device in use

        jmp     start
        times   4 - ($ - $$) db 0
card:   db      0               ; +4: 0 = AHA-1542CF, 1 = AHA-1640, 2 = IBM's

start:
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 7C00h
        cld
        mov     ax, 0202h       ; the second and third sectors
        mov     bx, 7E00h
        mov     cx, 0002h
        xor     dx, dx
        int     13h
        jc      start
        mov     al, 0FFh        ; the cards are asked, they don't interrupt
        out     0A1h, al
        xor     ax, ax
        mov     di, GO
        mov     cx, 64
        rep     stosw

        cmp     byte [card], 2
        je      .ibm
        call    ha_init
        jmp     .ready
.ibm:   call    ibm_init
.ready:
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
        xor     ax, ax
        mov     di, SENT
        mov     cx, 18
        rep     stosw
.again: mov     ax, DATASEG
        mov     fs, ax
        cmp     byte [GO], 2
        jne     .one
        mov     word [fs:0], 0
.one:   call    command
        mov     [HOW], al
        inc     dword [SENT]
        cmp     al, 1
        jb      .good
        ja      .next
        inc     dword [NOBODY]
        jmp     .next
.good:  inc     dword [GOOD]
        cmp     byte [GO], 2
        jne     .next
        mov     ax, [fs:0]
        cmp     ax, [WORD0]
        je      .next
        inc     dword [WRONG]
.next:  cmp     byte [GO], 2
        jne     .done
        inc     byte [CDB + 5]
        cmp     byte [STOP], 1
        jne     .again
.done:  mov     word [GO], 0
        jmp     idle

banner  db      "HDDATTACH READY", 13, 10, 0

        times   510 - ($ - $$) db 0
        dw      0AA55h

; ---------------------------------------------------------------------------

; Send the request's command; al = how it ended, as HOW.
command:
        cmp     byte [card], 2
        je      ibm_command

        mov     di, CCB
        push    di
        xor     ax, ax
        mov     cx, 32
        rep     stosw
        pop     di
        mov     al, [ID]
        shl     al, 5
        mov     [di + 1], al                    ; no direction said
        mov     cl, [CDBLEN]
        mov     [di + 2], cl
        mov     byte [di + 3], 18               ; sense after the CDB
        mov     ax, [LENGTH]
        xchg    al, ah
        mov     [di + 5], ax
        mov     byte [di + 7], DATASEG >> 12
        add     di, 18
        mov     si, CDB
        xor     ch, ch
        push    cx
        rep     movsb
        mov     dword [MBOX + 4], 0
        mov     dword [MBOX], (((CCB & 0FFh) << 24) | ((CCB >> 8) << 16) | 1)
        mov     dx, HA + 1                      ; start SCSI
        mov     al, 2
        out     dx, al
.wait:  cmp     byte [MBOX + 4], 0
        je      .wait
        mov     dx, HA                          ; clear the interrupt
        mov     al, 20h
        out     dx, al
        pop     cx
        mov     si, CCB + 18                    ; the sense
        add     si, cx
        mov     di, SENSE
        mov     cx, 18
        rep     movsb
        mov     ax, [CCB + 14]                  ; the card's word, the disk's
        mov     [WHY], al
        test    ax, ax
        jz      .end
        cmp     al, 11h                         ; selection timed out
        mov     al, 1
        je      .end
        inc     ax
        cmp     word [CCB + 14], 0200h
        je      .end
        mov     al, 0FFh
.end:   ret

ibm_command:
        mov     ax, 040Eh                       ; name the device
        xor     dh, dh
        mov     dl, [ID]
        shl     dl, 4
        or      dl, DEV
        mov     bl, 1Fh
        call    ibm_send
        mov     ax, 241Fh                       ; any SCSI command
        call    ibm_block
        mov     di, SCB + 24
        mov     si, CDB
        mov     cx, 6
        rep     movsw
        mov     al, [CDBLEN]
        mov     [SCB + 4], al
        mov     ax, [LENGTH]
        mov     [SCB + 12], ax
        mov     byte [SCB + 10], DATASEG >> 12
        call    ibm_start
        cmp     al, 10h
        je      .good
        mov     ax, [TSB + 16]
        cmp     al, 10h                         ; selection timed out
        mov     al, 1
        je      .end
        cmp     byte [TSB + 16], 20h            ; a check condition
        mov     al, 0FFh
        jne     .end
        mov     ax, 1C08h                       ; its sense
        call    ibm_block
        mov     word [SCB + 8], SENSE
        mov     word [SCB + 12], 18
        call    ibm_start
        mov     al, 2
        ret
.good:  xor     al, al
.end:   ret

; An empty control block with ax its command.
ibm_block:
        push    ax
        mov     di, SCB
        xor     ax, ax
        mov     cx, 24
        rep     stosw
        mov     di, TSB
        mov     cx, 16
        rep     stosw
        pop     word [SCB]
        mov     word [SCB + 2], 0400h           ; less data than asked for is no error
        mov     word [SCB + 16], TSB
        ret

; Start the control block; al = the kind of interrupt it ended with.
ibm_start:
        mov     ax, SCB
        xor     dx, dx
        mov     bl, 30h | DEV
; Send dx:ax to the card with the attention byte bl; al = the kind of interrupt.
ibm_send:
        push    dx
        push    ax
        mov     dx, IBM + 7
.busy:  in      al, dx
        test    al, 1
        jnz     .busy
        mov     dx, IBM
        pop     ax
        out     dx, ax
        inc     dx
        inc     dx
        pop     ax
        out     dx, ax
        inc     dx
        inc     dx
        mov     al, bl
        out     dx, al
        mov     dx, IBM + 7
.wait:  in      al, dx
        test    al, 2
        jz      .wait
ibm_eoi:
        mov     dx, IBM + 6
        in      al, dx
        push    ax
        and     al, 0Fh
        or      al, 0E0h
        mov     dx, IBM + 4
        out     dx, al
        pop     ax
        mov     [WHY], al
        and     al, 0F0h
        ret

ibm_init:
        mov     dx, IBM + 5                     ; DMA, no interrupts
        mov     al, 2
        out     dx, al
.old:   mov     dx, IBM + 7
        in      al, dx
        test    al, 2
        jz      .end
        call    ibm_eoi
        jmp     .old
.end:   ret

; Reset the AHA and give it its mailboxes.
ha_init:
        mov     dx, HA
        mov     al, 80h
        out     dx, al
.reset: in      al, dx
        and     al, 30h
        cmp     al, 30h
        jne     .reset
        cmp     byte [card], 0
        jne     .mail
        mov     al, 28h                         ; the 1542CF's mailbox lock
        call    ha_out
        call    ha_in
        call    ha_in
        mov     bl, al
        call    ha_done
        mov     al, 29h
        call    ha_out
        xor     al, al
        call    ha_out
        mov     al, bl
        call    ha_out
        call    ha_done
.mail:  mov     si, mbinit
        mov     cx, 5
.byte:  lodsb
        call    ha_out
        loop    .byte
        jmp     ha_done

ha_out: push    ax
        mov     dx, HA
.full:  in      al, dx
        test    al, 8
        jnz     .full
        pop     ax
        inc     dx
        out     dx, al
        ret

ha_in:  mov     dx, HA
.empty: in      al, dx
        test    al, 4
        jz      .empty
        inc     dx
        in      al, dx
        ret

ha_done:
        mov     dx, HA + 2
.run:   in      al, dx
        test    al, 4
        jz      .run
        mov     dx, HA
        mov     al, 20h
        out     dx, al
        ret

mbinit  db      1, 1, 0, MBOX >> 8, MBOX & 0FFh

        times   1536 - ($ - $$) db 0
