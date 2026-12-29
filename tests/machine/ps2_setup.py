"""The CMOS that IBM's Reference Diskette would leave in a PS/2 Model 55 SX or
80, so that a smoke test can start one with cards in it. Not a test itself.

The layout was read from the two BIOSes. Each place on the Micro Channel has
its card's number and the bytes for the card's registers 102h to 105h; the BIOS
gives them to the card at every start, and stops with 165 if another card is
there. 86Box gives a card the first free place in the order it makes them.
"""

import os
import struct

# Cards as (number, bytes for 102h to 105h).
ESDI_55SX = (0xDF9F, (0x15, 0x08, 0, 0))      # the 55 SX's own, always place 4
AHA1640 = (0x0F1F, (0x01, 0x33, 0xFB, 0x06))  # 330h, IRQ 11, DMA 6, BIOS at D8000h
SPOCK = (0x8EFF, (0x61, 0xEE, 0x02, 0x00))    # 3540h, BIOS at CC000h


def dual_async(first, second, on=True):
    """IBM's Dual Async Adapter/A, its connectors as these two of Serial 1 to 8."""
    return (0xEEFF, (0x80 | (second - 1) << 4 | (first - 1) << 1 | on, 0, 0, 0))


def modem(serial, on=True):
    """IBM's 300/1200/2400 Internal Modem/A as this one of Serial 1 to 8."""
    return (0xE016, ((serial - 1) << 1 | on, 0, 0, 0))


def checksum(data):
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = (crc << 1 ^ (0x1021 if crc & 0x8000 else 0)) & 0xFFFF
    return struct.pack(">H", crc)


def cmos(extended_kb):
    b = bytearray(64)
    b[0x0A:0x0E] = bytes((0x26, 0x02, 0x50, 0x80))
    b[0x10] = 0x40                                    # a 1.44 MB drive A:
    b[0x14] = 0x01                                    # there is a floppy drive
    b[0x15:0x19] = struct.pack("<HH", 640, extended_kb)
    b[0x31] = 0xBF                                    # serial port COM1, parallel LPT1
    b[0x37] = 0x19
    return b


def model_55sx(vmdir, cards):
    """2 MB, with {place: card}; the CPU and memory lines for 86box.cfg."""
    cards = {4: ESDI_55SX, **cards}
    b = cmos(1280)
    for place in range(1, 5):
        number, regs = cards.get(place, (0xFFFF, bytes(4)))
        struct.pack_into("<H", b, 0x19 + 2 * (place - 1), number)
        b[0x21 + 4 * (place - 1):0x25 + 4 * (place - 1)] = bytes(regs)
    b[0x32:0x34] = checksum(b[0x10:0x32])
    save(vmdir, "ibmps2_m55sx.nvr", b)
    return ["machine = ibmps2_m55sx", "cpu_family = i386sx", "cpu_speed = 16000000"]


def model_80(vmdir, cards):
    """The same for a Model 80, which keeps its places in a second memory."""
    b = cmos(1280)
    b[0x35:0x37] = b[0x17:0x19]
    b[0x32:0x34] = checksum(b[0x10:0x32])
    save(vmdir, "ibmps2_m80.nvr", b)
    s = bytearray(8192)
    for place in range(1, 9):
        number, regs = cards.get(place, (0xFFFF, bytes(4)))
        at = 0x23 * (place - 1)
        s[at:at + 7] = struct.pack("<HB", number, 0) + bytes(regs)
    s[0x161:0x163] = checksum(s[:0x161])
    s[0x189] = s[0x192] = 0xE0                        # what memory is fitted: 2 MB
    s[0x404] = 0x12
    save(vmdir, "ibmps2_m80_sec.nvr", s)
    return ["machine = ibmps2_m80", "cpu_family = i386dx", "cpu_speed = 20000000"]


def save(vmdir, name, data):
    folder = os.path.join(vmdir, "nvr")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, name), "wb") as f:
        f.write(data)


def write_config(vmdir, machine, floppy, ports, extra=()):
    """86box.cfg of a PS/2 that starts from this floppy; `machine` is what
    model_55sx() or model_80() gave, `ports` the lines of its ports' section."""
    with open(os.path.join(vmdir, "86box.cfg"), "w") as f:
        f.write("\n".join([
            "[Machine]", *machine, "cpu_multi = 1", "mem_size = 2048", "time_sync = local", "",
            "[Video]", "gfxcard = internal", "",
            "[Floppy and CD-ROM drives]", "fdd_01_type = 35_2hd", "fdd_01_fn = " + floppy, "fdd_02_type = none", "",
            "[Ports (COM & LPT)]", *ports, "", *extra]) + "\n")
