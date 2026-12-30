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
| DAC960M | MCA | **[unverified]** | unknown, no open driver found | Sold by IBM as a Streaming RAID Adapter/A **[unverified]**. |

Hardware, all **[unverified]**: Intel i960 CPU, one NCR 53C7xx SCSI chip per
channel, 2-32 MB DRAM cache, firmware in flash. A search snippet of a 1999
linux-scsi post describes an early board as "i960 25 MHz, three Symbios 53c720".

Recommendation: target **DAC960PD (1069:0002)** first, because Linux, FreeBSD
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

## 5. What is still missing (needs someone with web access or hardware)

The sandbox this research ran in could only reach GitHub, so none of the
following could be downloaded or checked. Nothing Mylex is present in the
86Box `roms` repository.

1. **Option ROM dumps** (essential for booting): DAC960E BIOS EPROM;
   DAC960P/PD BIOS (shipped as a flash image next to the firmware image).
   Record board revision, BIOS version and firmware version with each dump.
2. **EISA configuration file** `!MLX007x.CFG` and overlay from the DAC960E
   configuration diskette.
3. **DOS utilities** for testing: DACCF (configuration), the flash utility,
   DACMON/DACADM, plus driver disks (DOS ASPI, NetWare, OS/2, SCO, NT).
4. **Manuals**: DAC960 installation guides and the "DACCF Utilities
   Installation Guide and User Manual". Search results reported these leads
   (not opened):
   - `https://www.mrynet.com/FTP/Hardware/mylex/` (mirror of Mylex files,
     includes `z/FWPD351.DOC`, the 3.51 firmware release notes)
   - `https://archive.org/download/manualsonline-id-9b32dc43-6440-4288-840b-5e27aa408aa9/9b32dc43-6440-4288-840b-5e27aa408aa9.pdf`
     (PCI Disk Array Controller Drivers guide, Mylex P/N 775079-01)
   - `https://www.manualslib.com/manual/658909/Mylex-Dac960pg.html`
   - Wayback Machine copies of `ftp.mylex.com` and `www.mylex.com`
5. **A real card, if available**: PCI config space dump (`lspci -xxx`), the
   contents of BAR1, the EISA configuration bytes listed in 3.2, and the
   Linux/NetBSD boot messages.
6. **The original Mylex developer documentation** for the command set, if it
   survives anywhere. The open drivers were written from it but only cover
   what an OS driver uses.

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
