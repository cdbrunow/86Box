; tape_pace_guest.asm - a guest that times a SCSI or ATAPI tape drive, as a
; boot sector and the sectors after it.
;
; Used by tape_pace_smoke.py (Carrier Detect fork work item F21).
;
; It rewinds the tape, writes `records` records of 32 KB and a filemark, rewinds
; and reads them back, comparing each one's number and the whole of the last. The drive is ID 4 on an AHA-1542 or
; a BusLogic at 330h, driven through a mailbox, or the master on the first IDE channel,
; driven by PIO. The test writes `bus` and `records` into the image.
;
; Results, from 0000:0600:
;   +0  byte  1 while it runs, 2 when it is done, 0FFh when a command failed
;   +1  byte  the last command's status: SCSI target status or ATAPI status
;   +2  word  records that came back different
;   +4  dword BIOS timer ticks the writes took
;   +8  dword BIOS timer ticks the reads took
;
; Build: nasm -f bin -o guest.bin tape_pace_guest.asm (1024 bytes).

        bits    16
        org     7C00h

RESULT  equ     0600h
RECORD  equ     8000h           ; bytes in a record
OUTSEG  equ     2000h
INSEG   equ     3000h
MBOX    equ     0700h           ; one mailbox out, one in
CCB     equ     0710h
HA      equ     330h            ; status and control, then data, interrupt
IDE     equ     1F0h

        jmp     start
        times   4 - ($ - $$) db 0
bus:    db      0               ; +4: 0 = AHA-1542, 1 = ATAPI, 2 = BusLogic
        db      0
records: dw     64              ; +6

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
        mov     cx, 128
        rep     stosw
        mov     byte [RESULT], 1
        mov     si, banner
.print: lodsb
        test    al, al
        jz      .buffer
        mov     ah, 0Eh
        mov     bx, 0007h
        int     10h
        jmp     .print

.buffer:                        ; a record's contents: a count over itself
        mov     ax, OUTSEG
        mov     es, ax
        xor     di, di
        mov     cx, RECORD / 2
.fill:  mov     ax, di
        xor     ax, 5AA5h
        stosw
        loop    .fill

        cmp     byte [bus], 1
        je      .atapi
        call    ha_init
        jmp     .ready
.atapi: mov     dx, IDE + 206h  ; no interrupts from the channel
        mov     al, 2
        out     dx, al
.ready:
        mov     bp, 8           ; the unit attention of a new tape, and so on
.tur:   mov     si, cdb_tur
        call    command
        jnc     .rewind
        dec     bp
        jnz     .tur
        jmp     fail

.rewind:
        mov     si, cdb_rewind
        call    command
        jc      fail
        call    sync
        push    eax
        xor     bp, bp
.write: mov     ax, OUTSEG
        mov     es, ax
        mov     [es:0], bp
        mov     si, cdb_write
        call    command
        jc      fail
        inc     bp
        cmp     bp, [records]
        jb      .write
        pop     ebx
        mov     eax, [46Ch]
        sub     eax, ebx
        mov     [RESULT + 4], eax
        mov     si, cdb_mark
        call    command
        jc      fail
        mov     si, cdb_rewind
        call    command
        jc      fail

        mov     ax, INSEG
        mov     fs, ax
        xor     bp, bp
        call    sync
        push    eax
.read:  mov     word [fs:0], -1
        mov     si, cdb_read
        call    command
        jc      fail
        cmp     [fs:0], bp              ; the right record
        je      .right
        inc     word [RESULT + 2]
.right: inc     bp
        cmp     bp, [records]
        jb      .read
        pop     ebx
        mov     eax, [46Ch]
        sub     eax, ebx
        mov     [RESULT + 8], eax

        mov     ax, OUTSEG              ; the last one, all of it
        mov     ds, ax
        mov     es, [cs:inseg]
        xor     si, si
        xor     di, di
        mov     cx, RECORD / 2
        repe    cmpsw
        je      .done
        xor     ax, ax
        mov     ds, ax
        inc     word [RESULT + 2]
.done:  xor     ax, ax
        mov     ds, ax
        mov     byte [RESULT], 2
        jmp     $

fail:   mov     byte [RESULT], 0FFh
        jmp     $

        times   510 - ($ - $$) db 0
        dw      0AA55h

; ---------------------------------------------------------------------------

; Wait for a timer tick; eax = the count.
sync:   sti
        mov     eax, [46Ch]
.wait:  cmp     eax, [46Ch]
        je      .wait
        mov     eax, [46Ch]
        ret

; Run the command at ds:si: a data byte (0 none, 1 in, 2 out), then the CDB,
; six bytes. Carry set when it didn't end well.
command:
        cmp     byte [bus], 1
        je      packet

        mov     di, CCB
        push    ds
        pop     es
        xor     eax, eax
        mov     cx, 8
        push    di
        rep     stosd
        pop     di
        lodsb
        mov     byte [di + 1], 80h              ; ID 4, no direction said
        mov     byte [di + 2], 6                ; CDB's length
        mov     byte [di + 3], 14               ; sense after the CDB
        test    al, al
        jz      .cdb
        mov     byte [di + 5], RECORD >> 8
        mov     bl, OUTSEG >> 12
        cmp     al, 2
        je      .where
        mov     bl, INSEG >> 12
.where: mov     [di + 7], bl
.cdb:   lea     di, [di + 18]
        mov     cx, 3
        rep     movsw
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
        mov     al, [CCB + 14]
        or      al, [CCB + 15]
        mov     [RESULT + 1], al
        cmp     al, 1
        cmc
        ret

packet: lodsb
        mov     bl, al
        mov     dx, IDE + 6
        mov     al, 0A0h
        out     dx, al
        call    idle
        mov     dx, IDE + 1                     ; PIO
        xor     al, al
        out     dx, al
        mov     dx, IDE + 4                     ; at most 32 KB at a time
        out     dx, al
        inc     dx
        mov     al, RECORD >> 8
        out     dx, al
        mov     dx, IDE + 7
        mov     al, 0A0h
        out     dx, al
        call    idle
        mov     dx, IDE
        mov     cx, 3
        rep     outsw
        xor     ax, ax
        mov     cx, 3
.pad:   out     dx, ax
        loop    .pad
        xor     di, di
.phase: call    idle
        test    al, 8                           ; DRQ
        jz      .end
        mov     dx, IDE + 4
        in      al, dx
        mov     cl, al
        inc     dx
        in      al, dx
        mov     ch, al
        shr     cx, 1
        mov     dx, IDE
        cmp     bl, 2
        je      .out
        mov     ax, INSEG
        mov     es, ax
        rep     insw
        jmp     .phase
.out:   push    ds
        mov     ax, OUTSEG
        mov     ds, ax
        mov     si, di
        rep     outsw
        mov     di, si
        pop     ds
        jmp     .phase
.end:   mov     [RESULT + 1], al
        shr     al, 1                           ; ERR
        ret

; Wait until the drive isn't busy; al = its status.
idle:   mov     dx, IDE + 206h
        in      al, dx                          ; 400 ns
        in      al, dx
        in      al, dx
        in      al, dx
        mov     dx, IDE + 7
.busy:  in      al, dx
        test    al, 80h
        jnz     .busy
        ret

; Reset the AHA-1542 and give it its mailboxes.
ha_init:
        mov     dx, HA
        mov     al, 80h
        out     dx, al
.reset: in      al, dx
        and     al, 30h
        cmp     al, 30h
        jne     .reset
        cmp     byte [bus], 0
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

inseg   dw      INSEG
mbinit  db      1, 1, 0, MBOX >> 8, MBOX & 0FFh
cdb_tur    db   0, 00h, 0, 0, 0, 0, 0
cdb_rewind db   0, 01h, 0, 0, 0, 0, 0
cdb_mark   db   0, 10h, 0, 0, 0, 1, 0
cdb_read   db   1, 08h, 0, 0, RECORD >> 8, 0, 0
cdb_write  db   2, 0Ah, 0, 0, RECORD >> 8, 0, 0
banner  db      "TAPEPACE READY", 13, 10, 0

        times   1024 - ($ - $$) db 0
