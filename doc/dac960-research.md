# Mylex DAC960 emulation: research notes

Status: research only, no code yet. Facts marked **[src]** were read directly
from the driver sources listed in section 6. Facts marked **[unverified]** are
from memory or search-result snippets and need a primary source before anyone
relies on them.

## 1. Which card

"DAC960" is a family. The early-1990s members share one host command set
(Linux calls it "V1", NetBSD/FreeBSD call it the mlx v1-v5 interfaces) and
differ only in how the mailbox registers are reached.

| Board | Bus | Identification | Host interface | Notes |
|---|---|---|---|---|
| DAC960E | EISA | EISA IDs `MLX0070`-`MLX0077` (1, 2 or 3 channels) **[src]** | "v1": I/O ports in the slot's `zC80`-`zCDF` range **[src]** | Earliest model. Only NetBSD has an open driver for it. |
| DAC960P (single flash, fw 2.x) | PCI | 1069:0001 **[src]** | Same registers as PD, but *old* opcodes and structure layouts **[src]** | Linux needs fw 2.73+. |
| DAC960PD / PL / PU / P (dual flash, fw 3.x) | PCI | 1069:0002 **[src]** | "v3" / Linux "PD": BAR0 = I/O, 0x80 bytes **[src]** | Linux needs fw 3.51-0-04+. |
| DAC960PG | PCI | 1069:0010 **[src]** | "v4", memory mapped | 1997-ish, out of scope. |
| DAC960M | MCA | Adapter ID 8F6C (IBM variants 8FBB, 8F82), see 5.2 | 32 I/O ports, layout not yet confirmed | For the IBM PS/2. No open driver; DOS, OS/2, NT 3.1 and NetWare binaries found. |

Hardware, all **[unverified]**: Intel i960 CPU, one NCR 53C7xx SCSI chip per
channel, 2-32 MB DRAM cache, firmware in flash. A search snippet of a 1999
linux-scsi post describes an early board as "i960 25 MHz, three Symbios 53c720".

Initial recommendation (superseded by 5.3): target **DAC960PD (1069:0002)** first, because Linux, FreeBSD
and NetBSD all drive it and document it completely, then add the DAC960E EISA
front end (this tree already has EISA plumbing, see `src/scsi/scsi_aha1740.c`)
and the old-opcode DAC960P variant. The command back end is shared.

## 2. Emulation approach

Low-level emulation (i960 core + 53C7xx chips + real firmware) is not
practical: 86Box has no i960 core and the firmware/ASIC glue is undocumented.

High-level emulation is the realistic route, the same way the BusLogic and
Adaptec cards are done here: implement the host-visible mailbox registers and
answer firmware commands in C. The host only ever sees the mailbox interface,
so the i960 firmware image is **not** needed. What **is** needed from real
hardware is the x86 option ROM (the INT 13h BIOS and its built-in
configuration screen), unless we ship without boot support at first.

## 3. Host interface (all [src])

### 3.1 PD / "v3" (PCI 1069:0002 and 1069:0001)

BAR0 is an I/O range of 0x80 bytes. Linux reads the I/O base from BAR0 and a
second address from BAR1 for these two models.

| Offset | Register |
|---|---|
| 0x00-0x0C | Command mailbox, 13 bytes: opcode, command id, 11 parameter bytes |
| 0x0D | Status: command id |
| 0x0E-0x0F | Status word (16 bit) |
| 0x3F | Firmware error status during init (bit 2 = error pending; params at 0x00/0x01) |
| 0x40 | Inbound doorbell: bit0 new command / mailbox full, bit1 status ack / init busy, bit3 reset |
| 0x41 | Outbound doorbell: bit0 status available (write 1 to ack) |
| 0x43 | Interrupt enable |

Submit: host checks IDB bit0 clear, writes 13 mailbox bytes, writes IDB=1.
Complete: controller sets ODB bit0 and raises INTx; host reads id+status,
writes ODB=1 then IDB=2. One status at a time, so the emulation needs a
completion queue.

### 3.2 EISA / "v1" (DAC960E)

Offsets relative to slot base + 0xC80:

| Offset | Register |
|---|---|
| 0x09 | Interrupt enable |
| 0x0D | Inbound doorbell: bit0 mailbox full, bit1 status ack / init busy, bit4 reset |
| 0x0E | Outbound doorbell enable |
| 0x0F | Outbound doorbell: bit0 status available, bit1 reset, bit2 fw error pending |
| 0x10-0x1C | Command mailbox (13 bytes) |
| 0x1D | Status: command id |
| 0x1E-0x1F | Status word |
| 0x43 (port zCC3) | Config: high nibble selects IRQ (0xA0=11, 0xC0=12, 0xE0=14, 0x80=15), bit3 = level triggered |

NetBSD names further configuration bytes at zCC0, zCC1, zC8D and zC90-zC95
without documenting their contents. Those, and the `.CFG` file, must come from
the real EISA configuration diskette.

### 3.3 Command set

Opcodes (Linux `DAC960_V1_CommandOpcode_T`):

- I/O: Read 0x36, Write 0x37, ReadSG 0xB6, WriteSG 0xB7, ReadExtended 0x33,
  WriteExtended 0x34 (+SG 0xB3/0xB4), Flush 0x0A
- Old I/O (fw 2.x and EISA): Read 0x02, Write 0x03, ReadSG 0x82, WriteSG 0x83
- Inquiry: Enquiry 0x53 (old 0x05), Enquiry2 0x1C, GetLogicalDriveInformation
  0x19, GetDeviceState 0x50 (old 0x14), event log 0x72, GetErrorTable 0x17
- SCSI passthrough: DCDB 0x04, DCDB with SG 0x84
- Configuration: ReadConfiguration 0x4E, WriteConfiguration 0x4F,
  ReadConfig2 0x3D, WriteConfig2 0x3C, config on disk 0x4A/0x4B, label
  0x48/0x49, AddConfiguration 0x4C
- Maintenance: StartDevice 0x10, Start/Stop/ResetChannel 0x12/0x13/0x1A,
  Rebuild 0x09/0x16, CheckConsistency 0x0F/0x1E, RebuildStat 0x0C,
  bad block tables 0x0B/0x25/0x26
- Firmware flashing: LoadImage 0x20, StoreImage 0x21, ProgramImage 0x22

The mailbox layouts, Enquiry/Enquiry2/DeviceState/Config2/DCDB structures and
status codes are all defined in Linux `DAC960.h` and NetBSD `mlxreg.h`. The
old-versus-new differences are captured exactly by the Linux
`DAC960_P_To_PD_Translate*` helpers (Enquiry moves 64 bytes from offset 36 to
132; device state fields shift; read/write packs the drive number into
mailbox byte 3 instead of byte 7).

A minimum useful set for an OS driver to attach and do I/O: Enquiry, Enquiry2,
GetLogicalDriveInformation, GetDeviceState, Read/Write (plain and SG), Flush,
DCDB, event log. The DOS/BIOS configuration utilities additionally need the
configuration read/write commands, whose behaviour is only partly covered by
the open drivers.

## 4. Fit with 86Box

- Templates: `src/scsi/scsi_buslogic.c` (PCI, mailbox style, option ROM),
  `src/scsi/scsi_aha1740.c` (EISA registration via `eisa_add`).
- The card can register as a SCSI card in `scsi_cards[]` so the existing
  per-bus disk assignment UI attaches physical drives to its channels.
- Design question to settle: how logical ("system") drives map to 86Box
  disks. Simplest is one physical disk = one single-drive system drive, with
  the Mylex configuration stored in an NVR file so the card's own setup
  utility can still read and write it. Real RAID 0/1/5 striping across images
  would be needed for images taken from real arrays; it is optional otherwise.
- CD-ROM and tape on the card are reached through DCDB passthrough, which
  maps directly onto `scsi_device_command_phase0/1`.

## 5. Materials located (second pass, with open network access)

Nothing below is committed to this repository; these are third-party
binaries. `doc/dac960-fetch-references.sh` re-downloads all of it. SHA-1 values
are of the files as downloaded on 2026-12-30.

| What | Where | SHA-1 |
|---|---|---|
| Dell DAC960PL firmware 2.38 + flash utility (`Fwpl.238`, `Dac960fl.exe` V3.04) | archive.org item `dell-r18454`, `XLR-238.zip` | 9aa85b629bda5ae02fa89d4e81bd40806d278efb |
| DACCF 4.71 config utility, DACD diagnostics, DOS drivers (`DACDRVR.SYS`, `ASPIDAC.SYS`, `DAFCDA.SYS`), `DAC960FL` 4.10 | ardent-tool.com `RAID/daccf471.exe` | 5704e695a840435fe7e5a8af53b18dc79049575f |
| EISA upgrade kit: firmware 2.14/2.16, EISA BIOS 1.19 (`dacbios.119`), release notes | ardent-tool.com `RAID/dacupgd2-exe.zip` | ace7dc095231bf6f1e19c80c7f3573adee305c5d |
| **DAC960M diskette M-1**: `@8F6C.ADF`, `DACMCF.EXE` config utility, DOS/OS2/NT 3.1/NetWare drivers | ardent-tool.com `RAID/dacmcam1.exe` | d36362e63e81b7f5fe57e73da6c139d1dd6965a0 |
| IBM RAID option diskettes 1 and 2 v2.31 (`@8F82.ADF`, `RAIDCF34.EXE`, DOS/OS2/NT 3.5/NetWare drivers) | ardent-tool.com `disks/4227110.zip`, `disks/4227111.zip` | 3beb85ab494869261668d3c230ef543eb11a1363, 836b45cbd3f3756ecd3104f73c1504c350090991 |
| IBM Server 95 RAID adapter flash diskettes, firmware 1.61/1.62/1.63/1.99 | ardent-tool.com `disks/raid161a.zip` ... `raid199a.zip` | raid199a: 3349dfda23300f0061caf2ce2189505e465c4b4f |
| ADFs `@8F6C.ADF` (Mylex DAC960M), `@8FBB.ADF` (IBM "Passplay") | ardent-tool.com `adapters/adf/` | |
| Windows 95 miniport `DAC960NT.MPD` | ardent-tool.com `RAID/DAC960_W95.ZIP` | c3f7eced1896fffa559d99ad86d869ce53e04a6b |
| DACCF Utilities Installation Guide and User Manual (PDF + OCR text) | archive.org item `manualzilla-id-5910560` | f385a60105635eaebb3c20c922ccf7d3e22734e2 |
| Mylex Solutions Software Kit 3.03 CD (2000): NT4/2000 drivers, PG BIOS 4.10-50, manuals incl. `PCIDRVR.PDF`, `DACPG_PJ.PDF` | archive.org item `mylex-solutions-software-kit-3.03-800106-00-08p4072-2000` | cc22c58fe8e546f4c9b29be85c72569bc0d60f32 |
| SCO Unix driver kit 1.03 | archive.org item `mylex-dac-960-software-kit-for-sco-unix-v-1.03-1990` | not downloaded |
| Board photos, chip list, LED codes, POS/ADF notes for DAC960M and IBM Passplay/Cheetah | `https://www.ardent-tool.com/RAID/Passplay.html`, `Cheetah.html` | |

### 5.1 Firmware image format and the option ROMs inside it

Every 128 KB flash image examined has the same layout: an i960 loader at the
start, then a PKZIP "implode" archive at offset 0x5000 holding one member,
`DACZ0Z.IMA`. Plain `unzip` extracts it. The x86 option ROM sits at the tail
of that member and has a valid checksum:

| Flash image | Option ROM inside | Size | SHA-1 of ROM |
|---|---|---|---|
| `Fwpl.238` (PCI, Dell) | "DAC960P BIOS", PCIR header **1069:0001**, class 010400 | 8192 | db4e3308c33233c64e5448aa12bf498aefe57429 |
| `FWMMC.199`, `FWMC.163` (MCA, IBM) | "IBM RAID BIOS" 1.05, May 10 1994 | 4096 | a052f4047a62404ebf2ec593163afcf352365db2 |
| `fw2.214`, `fw3.214`, `fw5.214`, `fwa.216` (EISA) | "IBM RAID BIOS" 1.06, July 29 1994 (same ROM in all four) | 4096 | d1d29132b0a81410dff29e0c908d8374c184b55e |
| `dacbios.119` (EISA, separate file) | "DAC960 BIOS Version 1.19 - January 16, 1995", 14336-byte file, not a bare ROM image | | ed3131304ec405931f5fddd02f91ba19ea68a595 |

So a usable PCI option ROM exists today for the 1069:0001 board. This also
confirms the hardware list on the DAC960M: i960CA-25, two NCR 53C720, 8K
NVRAM, IBM "Miami" MCA interface chip (per the ardent-tool page).

### 5.2 Micro Channel (PS/2) specifics

From `@8F6C.ADF` (adapter ID 8F6C, 4 POS bytes):

- I/O: 32 ports at x C00h, x = 1,3,5,7,9,B,D,F, selected by POS[3] bits 5-3
- BIOS ROM: 8 KB window C0000-DE000 in 8 KB steps, POS[0] bits 5-1
- IRQ 14, 10 or 11: POS[0] bits 7-6 (00, 11, 10)
- Arbitration level: POS[1] bits 3-0; fairness, data parity and streaming
  enables also in POS[1]; "INT 13 support" enable in POS[2] bit 7

The IBM-branded cards use ID 8FBB (Passplay, firmware 1.6x-1.99, no INT 13
or IML boot support) and 8F82 (Cheetah, firmware 2.xx). IBM and Mylex
firmware are not interchangeable on real hardware.

#### MCA host interface (recovered by disassembly)

No open-source driver covers the MCA card. The layout below was recovered
from `DMC960.SYS` (Mylex DOS driver, 3650 bytes) and cross-checked against
the 4 KB "IBM RAID BIOS 1.05" option ROM; both agree. `DMC960.SYS` accepts
adapter IDs 8F6C, 8F82 and 8FBB with the same code, so the Mylex and IBM
cards share this interface. The 1.05 ROM accepts only 8FBB.

POS decoding as the software does it:

- POS[0] bits 5-2: memory window segment = C000h + n * 200h (8 KB steps)
- POS[0] bits 7-6: IRQ 14 (00), 12 (01), 11 (10), 10 (11). The ADF offers
  only 14, 11 and 10.
- POS[2] bit 7: INT 13h support (read only for IDs 8F82 and 8F6C)
- POS[3] bits 5-3: I/O base = 1C00h + n * 2000h

The 8 KB memory window holds the option ROM in its first 4 KB and shared RAM
above it. The command mailbox lives in that RAM, not in I/O space:

| Window offset | Use |
|---|---|
| 0000-0FFF | Option ROM |
| 1800-180F | RAM used by the BIOS for its own variables (saved INT 13h vector, I/O base at 180A, IRQ mask at 180D, first drive number at 180C, busy flag at 180E). `DMC960.SYS` reads 180C. |
| 188D | Written with 02h by the BIOS during its reset handshake |
| 1890-189C | Command mailbox, 13 bytes. Software waits for byte 1890 to read 00 before writing a new command, so the controller clears it on acceptance. |
| 189D | Status: command identifier |
| 189E-189F | Status word |

I/O ports (the arrangement mirrors the IBM SCSI adapter's attention /
basic-control / basic-status registers):

| Port | Use |
|---|---|
| base+4 | Attention, write: D0h = command posted in mailbox, D1h = status acknowledged |
| base+5 | Control, write: bit 0 interrupt enable, bit 1 always set by software, bit 6 acknowledges the interrupt (the line must drop at once; the status stays readable until D1h) |
| base+7 | Status, read: bit 1 = command complete, status valid |

Sequence: write mailbox, write D0h to attention; on interrupt (or polling
bit 1 of base+7) write 42h/43h to control, read base+7, read id and status
from 189D-189F, write D1h to attention, restore control.

Commands the BIOS and DOS driver issue use the old opcode set: Enquiry 05h,
Read 02h, Write 03h. Read/write mailbox layout: opcode, id, sector count,
0, 24-bit LBA (bytes 4-6), system drive (byte 7), 32-bit physical buffer
address (bytes 8-11). The BIOS presents a fixed geometry of 128 heads and
32 sectors per track.

One opcode not found in any open driver turned up while running the ROM:
**08h** returns a system drive's size in sectors as a 32-bit value at the
buffer address (drive number in mailbox byte 7). The BIOS uses it for INT 13h
functions 08h and 15h.

Verification: the 1.05 ROM was executed in an x86 emulator (Unicorn) against
a Python model of the protocol above. It completed its start-up handshake,
issued Enquiry, printed firmware "1.99", hooked INT 13h, and performed reads,
writes, and functions 08h/15h correctly, using IRQ 14 for completions.

Not yet examined: the OS/2 and NT drivers, and what the 4 KB ROM embedded in the EISA firmware
images actually is (it is labelled "IBM RAID BIOS 1.06" but does not contain
the same adapter ID checks).

Reference diskettes: the ADF format is plain text and both ADFs are in hand,
so 86Box's MCA setup needs nothing further.

### 5.3 Priorities (per project owner, 2026-12-30)

MCA and EISA come first; PCI is secondary. No ISA DAC960 was found in any
Mylex document or driver: the 1995 release notes list only EISA (DAC960-1/2,
-3, -5, DAC960E), PCI (DAC960P), Micro Channel and SCSI-to-SCSI models.

1. **EISA DAC960 / DAC960E.** Best documented of the two: NetBSD
   `mlx_eisa.c` gives the registers, BIOS 1.19 and firmware 2.14/2.16 are in
   hand, and DACCF 4.71 plus the DOS drivers support it. Old-style opcodes
   (section 3.3). Missing: the EISA `.CFG` file.
2. **MCA DAC960M** for the PS/2. ADF, drivers, config utility and an
   IBM-branded BIOS are in hand, and the register layout is now known
   (section 5.2).
3. **PCI DAC960P (1069:0001)**, whose option ROM is available. Report
   firmware 2.73 in Enquiry so the Linux driver accepts it.

Guest support: Linux and the BSDs only drive the PCI cards (NetBSD also
EISA). DOS, OS/2, NT 3.x and NetWare have EISA and MCA drivers.

### 5.4 Still missing

1. PCI BIOS and firmware for 1069:0002 (releases 2.73 and 3.51). Search
   results name `FWPD351.DOC` on `www.mrynet.com/FTP/Hardware/mylex/`, but
   that site's TLS certificate has expired and it could not be fetched. The
   Wayback Machine (`web.archive.org`) reset every connection from this
   sandbox, so archived `ftp.mylex.com` and
   `https://web.archive.org/web/20031219193118/ftp.isu.edu.tw/pub/Hardware/mylex/`
   are unchecked.
2. A Mylex-branded DAC960M BIOS. Only IBM-branded ROMs were found.
3. An OS/2 driver for the PCI cards (`DAC960.ADD`). MCA OS/2 drivers are in
   hand.
4. The EISA `.CFG` file (`!MLX007x.CFG`); not in any kit found so far.
5. Mylex's original command-set documentation.
6. Launch dates and model history remain unverified.

## 6. Reference sources (retrieved and read)

| File | Upstream | Pinned at |
|---|---|---|
| `drivers/block/DAC960.c`, `DAC960.h`, `Documentation/blockdev/README.DAC960` | torvalds/linux tag v4.18 (last release with this driver) | 85262cb1fbc5 |
| `drivers/scsi/myrb.c`, `myrb.h` (modern rewrite, cleaner structs) | torvalds/linux tag v6.6 | 5260836abb70 |
| `sys/dev/mlx/mlx.c`, `mlxreg.h`, `mlxvar.h`, `mlxio.h`, `mlx_pci.c`, `mlx_disk.c` | freebsd/freebsd-src main | bba9d3f068e8 |
| `sys/dev/ic/mlx.c`, `mlxreg.h`, `mlxvar.h`, `sys/dev/eisa/mlx_eisa.c`, `sys/dev/pci/mlx_pci.c` | NetBSD/src trunk | 1925ae00771d |

All are fetchable from `https://raw.githubusercontent.com/<repo>/<ref>/<path>`.
The NetBSD `mlx_eisa.c` is the only open description of the EISA interface.

Licensing: the Linux files are GPL-2.0 (compatible with 86Box); the BSD
drivers are 2-clause BSD. Structure layouts can be reimplemented from either.

## 7. Implementation status

`src/scsi/scsi_dac960.c` emulates the Micro Channel card (`dac960m_ibm`,
adapter ID 8FBB). It expects the 4096-byte option ROM (SHA-1
a052f4047a62404ebf2ec593163afcf352365db2, extracted as described in 5.1) at
`roms/scsi/mylex/ibm_raid_bios_1.05.bin`.

### 7.1 Commands of the 1.x firmware, as observed

Everything here was learned by running IBM's `DACMCF.EXE` 2.13, the option
ROM and `DMC960.SYS` against the emulation and logging what they send. None
of the opcodes marked "new" appear in the Linux or BSD drivers.

| Opcode | Meaning | Notes |
|---|---|---|
| 02h / 03h | Read / write | Old mailbox layout (section 5.2) |
| 82h / 83h | Read / write, scatter/gather | Not seen in use yet |
| 04h | Direct CDB | Byte 0 of the block is channel (high nibble) and target |
| 05h | Enquiry | Byte 39 (free state-change entries) must be >= 14 for DACMCF |
| 06h | **Write configuration** (new) | Block layout below |
| 07h | **Read configuration** (new) | Status 0002h when none is stored; DACMCF also handles 0105h and 0106h differently |
| 08h | **System drive size** (new) | 32-bit sector count; drive number in mailbox byte 7 |
| 09h, 16h | Rebuild, rebuild asynchronously | Mailbox bytes 2 and 3 are channel and target; 16h returns at once |
| 0Ah | Flush | |
| 0Ch | Rebuild status | 0105h means none in progress; otherwise three 32-bit values: system drive number, its size, blocks remaining (DACMCF shows 100 - remaining * 100 / size) |
| 17h | Error table | Four counters per channel and target; DACMCF's Drive Information needs it |
| 1Ch | Enquiry2 | Sent by IBM's OS/2 driver, which carries on after status 0105h |
| 10h | Start device / set state | Bytes 2, 3 channel and target; byte 4 new state, 0 = leave alone, 02h = write-only ("OFL" in DACMCF), 03h = online |
| 14h | Get device state | Reply layout still inferred |
| 3Dh / 3Ch | Read / write Config2 | DACMCF accepts status 0104h and carries on |

DACMCF's "Synchronize" simply reads and rewrites the whole system drive
with 02h/03h, and "Initialize" likewise uses ordinary writes. "Replace drive" sends 10h with state 02h for a disk that belongs to an
array, or state 10h (hot spare) for one that does not, then rewrites the
configuration; "Rebuild drive" sends 16h, then polls 0Ch until it fails
and checks the disk with 14h.

### 7.2 Configuration block (opcodes 06h/07h)

3532 bytes for this two-channel card, little-endian:

| Offset | Size | Content |
|---|---|---|
| 0 | 1 | Number of system drives (bytes 1-3 zero) |
| 4 + 420*i | 420 | System drive i (eight slots) |
| 3364 + 12*j | 12 | Physical disk j = channel * 7 + target (14 entries) |

System drive: byte 0 state (03h online, 04h critical, FFh offline), byte 1
RAID level (0, 1 or 5) with bit 7 set for write-back caching, byte 2 number of arms, byte 3 zero; then eight
52-byte arm entries. Arm entry: byte 0 = 01h; bytes 1-3 hold the creation
date (month, day, year) in the first arm only; then up to four 12-byte
extents, of which DACMCF fills one: channel, target, two zero bytes, 32-bit
start sector, 32-bit sector count.

Physical disk: byte 0 present, byte 1 = F1h (meaning unknown), byte 3 state
(00h dead, 02h write-only, 03h online, 10h hot spare), bytes 8-11
size in sectors rounded down to a megabyte.

A RAID 1 drive of two 63488-sector arms is shown as 31 MB and a RAID 5 of
three such arms as 62 MB, which fixes the capacity rules used here.

DACMCF's drive bays map to channel 0 targets 0-3 (bays 1-4) and channel 1
targets 1-3 (bays 5-7), the IBM Server 95 wiring.

### 7.3 What the emulation does

- Two channels of seven targets on the card's one 86Box SCSI bus:
  channel 0 is SCSI IDs 0-6, channel 1 is IDs 8-14.
- The configuration is stored in `dac960m_ibm_<n>.nvr`. Until one has been
  written, each fixed disk is presented as a system drive of its own; delete
  the file to return to that.
- RAID 0, RAID 1 (two disks, or the staggered "hybrid" form with more) and
  RAID 5, with 8 KB stripe units. **The on-disk arrangement is the
  emulation's own** and is not known to match real firmware, so images taken
  from a real array will not read correctly.
- One missing disk is tolerated at levels 1 and 5. A configured disk that
  goes missing is recorded as dead and stays dead when it returns, until it
  is rebuilt.
- Rebuilds run in the background at about 25 MB/s of emulated time (32
  rows of 8 KB every 10 ms) and report progress through 0Ch and Enquiry
  byte 42. The disk is write-only meanwhile: guest writes go to it too.
  Opcode 09h waits for completion; 16h does not. Any member found
  write-only is rebuilt without being asked, which is also how a rebuild
  resumes (from the start) after a power-off. Rewriting the configuration
  restarts a rebuild in progress.
- Timing: a command completes after the card's own 0.2 ms plus the time
  its busiest disk spent on it, the disks of an array being taken to work
  side by side. Each disk's time is what 86Box's disk model reports for the
  operation (seek and transfer, from the speed profile chosen for that
  disk), or the time to move the data over a 10 MB/s bus when no profile is
  set. Completions are timed one after another, as if the card ran its
  commands in order; real firmware overlaps them, so heavily queued loads
  come out somewhat slow. Rebuild speed is a fixed 25 MB/s regardless.
- A hot spare takes over automatically from a dead member of a RAID 1 or
  RAID 5 drive, provided it is large enough, and is rebuilt.
- Not implemented: bad-block tables, the event log, Config2 settings (DACMCF reports "Change RAID
  parameters" as unsupported), more than one extent per arm, write-back
  caching (the flag is stored and ignored).

### 7.4 What has been tested (2026-12-31)

Built into 86Box (Release, Qt offscreen, `-DAUTOMATION=ON`) and driven
through the automation socket on an emulated **IBM PS/2 Model 80 (type 2)**,
386DX-20, 4 MB.

Single disk, no configuration:

| Test | Result |
|---|---|
| Reference diskette 1.12 with `@8FBB.ADF` added, automatic configuration | Completes; card enabled, IRQ 14, window DE000h, I/O 1C00h |
| Option ROM at POST | Prints "1.05 - May 10, 1994", firmware "1.99", drive count |
| IBM DOS 5.00 from floppy, BIOS only | Drive visible; FDISK creates and activates a partition |
| FreeDOS 1.3 from floppy | `format c: /s /u` with full surface scan, no errors |
| Boot from the card, no floppy | Works (see note) |
| IBM DOS 5 with `DMC960.SYS` and `RAIDASPI.SYS` | Both load; file copy verified |

Seven disks (four on channel 0, three on channel 1), arrays made in DACMCF:

| Test | Result |
|---|---|
| Create array of three disks and one of two; define RAID 5 (62 MB) and RAID 1 (31 MB); save | "Saved configuration successful" |
| Reboot | ROM reports 2 drives; FreeDOS sees both |
| FDISK, FORMAT with surface scan, XCOPY of 73 files to each | No errors; host check: mirror halves identical, RAID 5 parity consistent over the whole array |
| Remove one RAID 5 disk | DACMCF shows it "DDD" and the drive "Critical"; files compare equal; new file written and verified |
| Put the (stale) disk back | Stays "DDD" |
| DACMCF Replace drive, then Rebuild drive | "OFL", then "Rebuild completed successfully", "ONL" |
| DACMCF Synchronize | "successfull" |
| After rebuild | Files compare equal, including the one written while degraded; parity consistent |

Later the same day, same machine:

| Test | Result |
|---|---|
| Make the mirror bootable from inside FreeDOS (`sys`, `fdisk /ambr` with a classic boot record) and boot with no floppy | Boots from the RAID 1 array |
| Same with the mirror's first disk removed | Boots; file copy verified |
| OS/2 Warp 3 installation diskettes, Diskette 1 modified to load IBM's `IBMRAID.ADD` (no `IBMINT13.I13`) and start `CMD.EXE` | Driver loads; `dir` and `copy` on both arrays, using interrupt-driven and scatter/gather (83h) commands; files later compare equal under DOS |
| DACMCF: define hot spare, with one mirror disk already dead | Spare takes over at the next start; array "Good", old disk "DDD" and unassigned; host check: spare identical to the surviving disk |
| DACMCF: Drive information, Change write policy, Initialize, Delete array | All work; after deleting, the ROM reports one drive |
| DACMCF: Change RAID parameters | "Selected option is not supported" (Config2 is refused) |

Background rebuild, on a 499 MB two-disk mirror made for the purpose:

| Test | Result |
|---|---|
| Fail one disk, return it stale, DACMCF Replace drive then Rebuild drive | Progress bar advances 26, 32, 42 ... 96, 100 over about 20 s of emulated time; "Rebuild completed successfully"; host check: halves identical |
| DACMCF Replace drive on a dead disk that is in no array | Disk becomes a hot spare ("HSP") |

With I/O timing in place and the disks on the "1997, 5400 rpm" profile, the
386DX-20 boots FreeDOS from the mirror, copies a 79 KB file in 2.6 s and 73
files (about 1 MB) in 8.0 s of emulated time, and the copies compare equal.

The first OS/2 attempt trapped in the driver. Cause: its interrupt handler
acknowledges the interrupt through control bit 6 and expects the line to
drop then; the emulation kept it raised until the status acknowledge. Fixed.

Outside the emulator, two stub harnesses link the C file against fake
services under ASan/UBSan: one covers every command, the other runs about
2000 random reads and writes per system drive against shadow copies across
RAID 0, 1 (two- and three-disk) and 5, including degraded operation,
rebuild (waited-for and background, with reads and writes during it, a
progress query, a second request refused as busy, and resumption after a
restart), hot-spare takeover, persistence of the dead state and double
failure.

Note on booting: the boot record FreeDOS FDISK writes takes the drive number
from DL, and the Model 80 BIOS enters it with DL=0, so it fails with "read
error". A boot record that takes the drive from the partition entry boots
normally. This is not a card issue.

### 7.5 Not done yet

- A full OS/2 installation onto an array (only the driver was exercised from
  the installation diskettes), and the NT 3.1 and NetWare drivers.
- DACMCF: backup/restore configuration to diskette, Format drive.
- IBM's own `RAIDCF34.EXE`; the Mylex `DMC960.ADD` (the IBM driver was used).
- EISA and PCI front ends.
- **Later: RAID parameters (Config2, opcodes 3Dh/3Ch).** Currently refused
  with 0104h, so DACMCF's "Change RAID parameters" says "not supported".
  Needs the 1.x block layout confirmed against DACMCF (the Linux and FreeBSD
  structures describe later firmware), a configurable stripe size in the
  RAID mapping (now fixed at 8 KB), and the rebuild rate wired to the
  background rebuild speed. Do not store the settings without honouring
  them.
- The stub harnesses and automation scripts are not in the repository.
