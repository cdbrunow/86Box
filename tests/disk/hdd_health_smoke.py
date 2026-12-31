#!/usr/bin/env python3
"""End-to-end smoke test of a hard disk's health: `hdd_NN_health` and `hdd health`.

Headless machines with a disk whose sectors 1000 and 1003 can't be read and
whose sector 1010 is weak, by a file of src/disk/hdd_health.c's form. On an IDE
disk, worked from here by its registers:

    good       a read before the first bad sector is as from any disk
    read       READ SECTORS over both: the sectors before 1000, then 2 s, then
               an error (51h, 40h) with 1000 in the registers
    verify     READ VERIFY SECTORS the same, from 1001 on: 1003
    multiple   READ MULTIPLE by 4: the block before is handed over, the one
               with 1000 in it isn't
    write      a write of 1000 goes well; the read fails as before
    weak       1010 is read now and then: about 3 times in 10
    smart      the values, raw numbers and status of the file; 9, the hours,
               goes on counting from the file's
    health     `hdd health` with another file, with none, and its errors, which
               leave the disk as it was
    reset      `reset hard` keeps the disk's health

on two other PCs' IDE disks:

    int13      through an IBM ValuePoint's BIOS, as DOS asks: a read and a verify
               over 1000 end with an error, others well
    dma        READ DMA by a P/I-P55TP4XE's bus master over 1000: 2 s, then the
               error; one before it goes well

on three SCSI cards (an AHA-1542CF, an AHA-1640 and IBM's in PS/2s):

    read       READ (10): a medium error (3h, 11h) with 1000, after 2 s
    verify     WRITE AND VERIFY (10) the same; VERIFY (10), which moves no
               data, at once; WRITE goes well
    defects    READ DEFECT DATA: the moved sectors, in each of three forms; none
               from the factory
    detach     `hdd detach` and `hdd attach`: a whole disk again
    number     a sector past 65,535 is told by its own number

on the ESDI disk of a PS/2 Model 55 SX, through its BIOS:

    esdi       a read and a verify over 1000 end with an error, others well

and files:

    files      a missing file and a broken one in 86box.cfg: a whole disk; 86Box
               keeps the key when it saves 86box.cfg

How to run
----------
    python3 tests/disk/hdd_health_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The build needs automation (-D AUTOMATION=ON); `nasm` must be on PATH. Prints
one PASS/FAIL line per case; exits 0 when all pass, 1 when any fails, 2 when
the harness itself can't run.
"""

import argparse
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
for folder in ("device", "machine", "scsi", os.path.join("device", "modem")):
    sys.path.insert(0, os.path.join(HERE, "..", folder))
import hdd_attach_smoke as scsi  # noqa: E402
import ps2_setup as ps2  # noqa: E402
from char_modem_dial_smoke import F1, HarnessError, Machine, tail  # noqa: E402
from serial_cut_smoke import write_config  # noqa: E402

GEOMETRY = (32, 8, 64)  # sectors, heads, cylinders: 16,384 sectors
ESDI = (26, 6, 762)
BIG = (63, 16, 1024)
FAR = 0x8C6B0  # each of its bytes has bits that the one above hasn't
BAD, BAD2, WEAK = 1000, 1003, 1010
HEALTH = """# what is wrong with this disk
attr 5 10 64

attr 9 100 1234
attr 194 100 41
attr 197 100 3
bad 1003
weak 1010
bad 1000
moved 70
moved 9
"""
GO, DATA = 0x9000, 0x20000
BSY, DRQ, ERR = 0x80, 0x08, 0x01
TRIED = (1900, 2400)  # ms a read of a bad sector takes


def make_disk(path, geometry):
    """A raw image whose every sector starts with its own number."""
    with open(path, "wb") as f:
        for n in range(math.prod(geometry)):
            f.write(struct.pack("<I", n) * 128)


def tried(ms):
    return TRIED[0] <= ms <= TRIED[1]


class Ide:
    """The first IDE disk, by its registers at 1F0h."""

    def __init__(self, g):
        self.g = g

    def ms(self):
        return self.g.ask("status")["ms"]

    def wait(self):
        """Wait while the drive is busy: its status."""
        for _ in range(4000):
            status = self.g.ask("ior 0x3f6 1")["values"][0]
            if not status & BSY:
                return status
            time.sleep(0.005)
        raise HarnessError("the drive stayed busy")

    def command(self, op, lba, count=1, feature=0):
        self.wait()
        for reg, value in ((0x1F6, 0xE0 | lba >> 24), (0x1F1, feature), (0x1F2, count), (0x1F3, lba & 0xFF),
                           (0x1F4, lba >> 8 & 0xFF), (0x1F5, lba >> 16 & 0xFF), (0x1F7, op)):
            self.g.ask("iow 0x%x 1 %d" % (reg, value))

    def sector(self):
        words = [self.g.ask("ior 0x1f0 2")["values"][0] for _ in range(256)]
        return struct.pack("<256H", *words)

    def where(self):
        regs = [self.g.ask("ior 0x%x 1" % r)["values"][0] for r in (0x1F3, 0x1F4, 0x1F5)]
        return regs[0] | regs[1] << 8 | regs[2] << 16

    def read(self, op, lba, count, block=1):
        """Read by PIO: the sectors' own numbers, then None or (status, error,
        sector, ms it took to say so)."""
        self.command(op, lba, count)
        got = []
        while True:
            start = self.ms()
            status = self.wait()
            took = self.ms() - start
            if status & ERR:
                return got, (status, self.g.ask("ior 0x1f1 1")["values"][0], self.where(), took)
            if not status & DRQ:
                return got, None
            for _ in range(min(block, count - len(got))):
                got.append(struct.unpack("<I", self.sector()[:4])[0])
            if len(got) == count:
                return got, None

    def verify(self, lba, count):
        self.command(0x40, lba, count)
        start = self.ms()
        status = self.wait()
        took = self.ms() - start
        if status & ERR:
            return status, self.g.ask("ior 0x1f1 1")["values"][0], self.where(), took
        return None

    def smart(self):
        """{id: (value, raw)}, and whether the drive says it is failing."""
        self.command(0xB0, 0xC24F00, 1, 0xD0)
        self.wait()
        data = self.sector()
        assert sum(data) & 0xFF == 0
        attrs = {}
        for at in range(2, 362, 12):
            if data[at]:
                attrs[data[at]] = (data[at + 3], int.from_bytes(data[at + 5:at + 11], "little"))
        self.command(0xB0, 0xC24F00, 1, 0xDA)
        self.wait()
        key = self.where() >> 8
        return attrs, {0xC24F: False, 0x2CF4: True}[key]


def bad(got, sector):
    """An error of READ or VERIFY at this sector, after the drive tried."""
    return got is not None and got[:3] == (0x51, 0x40, sector) and tried(got[3])


def run_ide(g, vmdir, report):
    d = Ide(g)
    got = d.read(0x20, 990, 3)
    report("ide good", got == ([990, 991, 992], None), got)
    got = d.read(0x20, 997, 8)
    report("ide read", got[0] == [997, 998, 999] and bad(got[1], BAD), got)
    got = [d.verify(900, 100), d.verify(1001, 6)]
    report("ide verify", got[0] is None and bad(got[1], BAD2), got)

    d.command(0xC6, 0, 4)
    d.wait()
    got = d.read(0xC4, 995, 12, 4)
    report("ide multiple", got[0] == [995, 996, 997, 998] and bad(got[1], BAD), got)

    d.command(0x30, BAD, 1)
    d.wait()
    for _ in range(256):
        g.ask("iow 0x1f0 2 0x4242")
    status = d.wait()
    got = [status, d.read(0x20, BAD, 1)]
    report("ide write", status & ERR == 0 and got[1][0] == [] and bad(got[1][1], BAD), got)

    reads = [d.read(0x20, WEAK, 1) for _ in range(60)]
    well = sum(r == ([WEAK], None) for r in reads)
    others = [r for r in reads if r != ([WEAK], None) and not bad(r[1], WEAK)]
    report("ide weak", 6 <= well <= 32 and not others, "%d of 60 read, others %s" % (well, others))

    attrs, failing = d.smart()
    report("ide smart", failing and attrs[5] == (10, 64) and attrs[9] == (100, 1234) and attrs[194] == (100, 41)
           and attrs[197] == (100, 3) and attrs[10] == (100, 0) and attrs[199] == (200, 0), (attrs, failing))

    other = os.path.join(vmdir, "other file.txt")
    broken = os.path.join(vmdir, "broken.txt")
    with open(other, "w") as f:
        f.write("bad 5\nattr 5 11 63\r\n")
    wrong = []
    reply = g.ask("hdd health 1 " + other)
    if {k: reply[k] for k in ("disk", "bad", "weak", "moved")} != {"disk": 1, "bad": 1, "weak": 0, "moved": 0}:
        wrong.append(reply)
    if d.read(0x20, BAD, 1)[1] is not None or not bad(d.read(0x20, 5, 1)[1], 5):
        wrong.append("the other file isn't the disk's")
    attrs, failing = d.smart()
    if failing or attrs[5] != (11, 63):
        wrong.append(("smart", attrs[5], failing))
    for text in ("bad\n", "bad 5 6\n", "bad -1\n", "bad 4294967296\n", "worse 5\n", "attr 5 100\n", "attr 256 1 1\n",
                 "bad 5" + " " * 200 + "\n", "bad 1\n" * 8193, "attr 1 1 1\n" * 33):
        with open(broken, "w") as f:
            f.write(text)
        got = g.m.request("hdd health 1 " + broken)
        if got.get("error") != "cannot read that file; the log says why":
            wrong.append((text[:20], got))
    for line, want in (("hdd health 1 " + broken + ".none", "cannot read that file; the log says why"),
                       ("hdd health 1 " + vmdir, "cannot read that file; the log says why"),
                       ("hdd health 3", "no such hard disk"), ("hdd health x", "no such hard disk"),
                       ("hdd health", "usage: hdd attach")):
        got = g.m.request(line)
        if not got.get("error", "").startswith(want):
            wrong.append((line, got))
    if not bad(d.read(0x20, 5, 1)[1], 5):
        wrong.append("a refused file changed the disk")
    g.ask("reset hard")
    boot(g.m)
    report("ide reset", bad(d.read(0x20, 5, 1)[1], 5), "sector 5 after a reset")
    g.ask("hdd health 1")
    attrs, failing = d.smart()
    if d.read(0x20, 5, 1) != ([5], None) or failing or attrs[5] != (100, 0):
        wrong.append("the disk isn't whole again")
    report("ide health", not wrong, wrong or "as it should be")


def bios(g, function, lba, count, geometry):
    """int 13h: the BIOS's status, or 0."""
    spt, heads, _ = geometry
    cylinder = lba // (spt * heads)
    g.ask("memw 0x%x %s" % (GO + 1, bytes((function, count, lba % spt + 1 | cylinder >> 8 << 6, cylinder & 0xFF,
                                           lba // spt % heads)).hex()))
    g.ask("memw 0x%x 01" % GO)
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        if g.ask("memr 0x%x 1" % GO)["data"] == "00":
            status, carry = bytes.fromhex(g.ask("memr 0x%x 2" % (GO + 6))["data"])
            return status if carry else 0
        time.sleep(0.02)
    raise HarnessError("the BIOS never came back")


def run_bios(g, name, geometry, report):
    got = [bios(g, 2, 990, 4, geometry)]
    got.append(struct.unpack("<I", bytes.fromhex(g.ask("memr 0x%x 4" % DATA)["data"]))[0])
    got += [bios(g, 2, 998, 4, geometry), bios(g, 4, 998, 4, geometry), bios(g, 0, 0, 0, geometry),
            bios(g, 4, 990, 4, geometry), bios(g, 3, BAD, 1, geometry), bios(g, 2, BAD, 1, geometry)]
    report(name, got[0] == 0 and got[1] == 990 and got[2] and got[3] and got[4:7] == [0, 0, 0] and got[7], got)


def run_dma(g, report):
    """READ DMA through the PIIX's bus master, its table and buffer in the guest's memory."""
    d = Ide(g)
    dev = dma_device(g)
    base = int.from_bytes(bytes.fromhex(g.ask("pcir 0 %d 1 0x20" % dev)["data"]), "little") & 0xFFF0
    g.ask("pciw 0 %d 1 4 05" % dev)

    def read(lba, count):
        g.ask("memw 0x30000 %s" % struct.pack("<IHH", DATA, count * 512, 0x8000).hex())
        g.ask("memw 0x%x %s" % (DATA, "ff" * 4))
        for port, width, value in ((base, 1, 0), (base + 2, 1, 6), (base + 4, 4, 0x30000)):
            g.ask("iow 0x%x %d %d" % (port, width, value))
        start = d.ms()
        d.command(0xC8, lba, count)
        g.ask("iow 0x%x 1 9" % base)
        status = d.wait()
        took = d.ms() - start
        g.ask("iow 0x%x 1 0" % base)
        if status & ERR:
            return status, g.ask("ior 0x1f1 1")["values"][0], d.where(), took
        return struct.unpack("<I", bytes.fromhex(g.ask("memr 0x%x 4" % DATA)["data"]))[0]

    got = [read(900, 16), read(996, 16), read(1100, 16)]
    report("dma", got[0] == 900 and bad(got[1], BAD) and got[2] == 1100, got)


def dma_device(g):
    """The PCI device whose function 1 is an IDE bus master."""
    for dev in range(32):
        reply = g.ask("pcir 0 %d 1 0x08" % dev)
        if reply["present"] and reply["data"][4:8] == "0101":
            return dev
    raise HarnessError("no IDE bus master")


def run_scsi(g, name, n, image, report):
    def timed(cdb, length=0):
        start = g.ask("status")["ms"]
        how = g.do(0, cdb, length)
        took = g.ask("status")["ms"] - start
        sense = bytes.fromhex(g.ask("memr 0x%x 18" % (scsi.RESULT + 18))["data"])
        return how, struct.unpack(">I", sense[3:7])[0], took

    def medium(got, sector):
        return got[:2] == ((3, 0x11), sector) and tried(got[2])

    g.do(0, scsi.TUR)
    got = [g.do(0, scsi.rw(0x28, 990, 8), 4096), timed(scsi.rw(0x28, 996, 8), 4096)]
    report(name + " read", got[0] == scsi.WELL and medium(got[1], BAD), got)
    got = [g.do(0, scsi.rw(0x2F, 900, 100)), timed(scsi.rw(0x2F, 1001, 8)), g.do(0, scsi.rw(0x2A, BAD, 1), 512),
           timed(scsi.rw(0x2E, BAD, 1), 512), g.do(0, scsi.rw(0x2E, 900, 1), 512)]
    report(name + " verify", got[0] == got[2] == got[4] == scsi.WELL and got[1][:2] == ((3, 0x11), BAD2) and medium(got[3], BAD),
           got)

    def defects(form):
        how = g.do(0, bytes((0x37, 0, form, 0, 0, 0, 0, 0, 64, 0)), 64)
        return g.data(20).hex() if how == scsi.WELL else how

    # Sectors 9 and 70: cylinder 0, head 0 and 2, sectors 9 and 6.
    want = ["00080008" + "00000009" + "00000046", "000c0010" + "0000000000001200" + "0000000200000c00",
            "000d0010" + "0000000000000009" + "0000000200000006", "00100000", (5, 0x24)]
    got = [defects(form) for form in (0x08, 0x0C, 0x0D, 0x10, 0x09)]
    report(name + " defects", all(a == b or isinstance(b, str) and str(a).startswith(b) for a, b in zip(got, want)),
           got)

    g.ask("hdd detach %d" % n)
    g.attach(n, 0, GEOMETRY, image)
    got = [g.do(0, scsi.TUR), g.do(0, scsi.rw(0x28, 996, 8), 4096)]
    report(name + " detach", got == [scsi.ATTENTION, scsi.WELL], got)

    big = os.path.join(os.path.dirname(image), "big.img")
    with open(big, "wb") as f:
        f.truncate(math.prod(BIG) * 512)
    with open(big + ".health", "w") as f:
        f.write("bad %d\n" % FAR)
    g.ask("hdd detach %d" % n)
    g.attach(n, 0, BIG, big)
    g.ask("hdd health %d %s.health" % (n, big))
    g.do(0, scsi.TUR)
    got = timed(scsi.rw(0x28, FAR, 1), 512)
    report(name + " number", medium(got, FAR), got)


OTHERS = {"int13": ("valuepoint433", "i486dx", "33333333", "1", "internal"),
          "dma": ("p54tp4xe", "pentium_p54c", "75000000", "1.5", "et4000w32p_pci")}


def another_pc(vmdir, name):
    """Make write_config's PC one of these, with 8 MB."""
    path = os.path.join(vmdir, "86box.cfg")
    machine, family, speed, multi, video = OTHERS[name]
    with open(path) as f:
        cfg = f.read()
    for old, new in (("vli486sv2g", machine), ("i486dx2", family), ("66666666", speed),
                     ("cpu_multi = 2", "cpu_multi = " + multi), ("4096", "8192"), ("et4000w32i_vlb", video)):
        cfg = cfg.replace(old, new)
    with open(path, "w") as f:
        f.write(cfg.replace("[Machine]", "[Input devices]\nmouse_type = ps2\n\n[Machine]"))


def boot(m, banner="HDDHEALTH READY", limit=240):
    deadline = time.monotonic() + limit
    pressed = 0.0
    while time.monotonic() < deadline:
        text = "\n".join(m.screen())
        if banner in text:
            return
        # The BIOS's CMOS stop, or 162: IBM's SCSI card has no list of its disks.
        if "161" in text and "Esc" in text and time.monotonic() - pressed > 3:
            m.press(0x01)  # the ValuePoint's "Bad CMOS Battery"
            pressed = time.monotonic()
        elif ("F1" in text or "16" in text) and time.monotonic() - pressed > 3:
            m.press(F1)
            pressed = time.monotonic()
        time.sleep(0.5)
    raise HarnessError("the guest never started; screen: %s" % tail(m.screen()))


def assemble(nasm, source, vmdir):
    out = os.path.join(vmdir, "guest.bin")
    subprocess.run([nasm, "-f", "bin", "-o", out, source], check=True)
    with open(out, "rb") as f:
        code = f.read()
    img = os.path.join(vmdir, "guest.img")
    with open(img, "wb") as f:
        f.write(code + bytes(1474560 - len(code)))
    return img


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--86box", dest="exe", required=True)
    parser.add_argument("--rompath")
    parser.add_argument("--nasm", default="nasm")
    parser.add_argument("--only", help="one machine: ide, int13, dma, files, aha1542, aha1640, ibm or esdi")
    args = parser.parse_args()

    if not shutil.which(args.nasm):
        print("%s isn't installed" % args.nasm, file=sys.stderr)
        return 2

    failed = []

    def report(name, ok, got):
        print("%s %s: %s" % ("PASS" if ok else "FAIL", name, got), flush=True)
        if not ok:
            failed.append(name)

    workdir = tempfile.mkdtemp(prefix="hddhealth-")
    m = None
    try:
        for name in ("ide", "int13", "dma", "files", "aha1542", "aha1640", "ibm", "esdi"):
            if args.only not in (None, name):
                continue
            vmdir = os.path.join(workdir, name)
            os.mkdir(vmdir)
            image = os.path.join(vmdir, "disk.img")
            geometry = ESDI if name == "esdi" else GEOMETRY
            make_disk(image, geometry)
            with open(os.path.join(vmdir, "disk.health"), "w") as f:
                f.write(HEALTH if name != "files" else HEALTH + "bad x\n")
            is_scsi = name in ("aha1542", "aha1640", "ibm")
            source = os.path.join(HERE, "..", "scsi", "hdd_attach_guest.asm") if is_scsi else \
                os.path.join(HERE, "hdd_health_guest.asm")
            floppy = assemble(args.nasm, source, vmdir)
            shape = "%d, %d, %d, 0, " % geometry

            if name in ("ide", "int13", "dma", "files"):
                hdc = "internal" if name in OTHERS else "ide_isa"
                keys = ["[Storage controllers]", "hdc_1 = " + hdc, "", "[Hard disks]",
                        "hdd_01_parameters = " + shape + "ide", "hdd_01_ide_channel = 0:0", "hdd_01_fn = disk.img",
                        "hdd_01_health = disk.health"]
                if name == "files":
                    shutil.copy(image, os.path.join(vmdir, "second.img"))
                    keys += ["hdd_02_parameters = " + shape + "ide", "hdd_02_ide_channel = 0:1",
                             "hdd_02_fn = second.img", "hdd_02_health = absent.health"]
                write_config(vmdir, floppy, [], [*keys, ""])
                if name in OTHERS:
                    another_pc(vmdir, name)
            elif name == "esdi":
                ps2.write_config(vmdir, ps2.model_55sx(vmdir, {}), floppy, [], [
                    "[Storage controllers]", "hdc_1 = internal", "", "[Hard disks]",
                    "hdd_01_parameters = " + shape + "esdi", "hdd_01_esdi_channel = 0", "hdd_01_fn = disk.img",
                    "hdd_01_health = disk.health", ""])
            else:
                card = ("aha1542", "aha1640", "ibm").index(name)
                with open(floppy, "r+b") as f:
                    f.seek(4)
                    f.write(bytes((card,)))
                disk = ["hdd_01_parameters = " + shape + "scsi", "hdd_01_scsi_location = 0:00", "hdd_01_fn = disk.img",
                        "hdd_01_health = disk.health", ""]
                if name == "aha1542":
                    write_config(vmdir, floppy, [], [
                        "[Storage controllers]", "scsicard_1 = aha154xcf", "",
                        "[Adaptec AHA-154xCF #1]", "base = 0330", "bios_addr = 00000", "", "[Hard disks]", *disk])
                elif name == "aha1640":
                    ps2.write_config(vmdir, ps2.model_55sx(vmdir, {1: ps2.AHA1640}), floppy, [], [
                        "[Storage controllers]", "scsicard_1 = aha1640", "", "[Hard disks]", *disk])
                else:
                    ps2.write_config(vmdir, ps2.model_80(vmdir, {1: ps2.SPOCK}), floppy, [], [
                        "[Storage controllers]", "scsicard_1 = spock", "", "[Hard disks]", *disk])

            m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
            m.start()
            g = scsi.Guest(m)
            boot(m, scsi.BANNER if is_scsi else "HDDHEALTH READY")
            if name == "ide":
                run_ide(g, vmdir, report)
            elif name == "int13":
                run_bios(g, "int13", geometry, report)
            elif name == "dma":
                run_dma(g, report)
            elif name == "files":
                d = Ide(g)
                got = d.read(0x20, 999, 3)
                log = g.ask("log")["text"]
                m.stop()
                with open(os.path.join(vmdir, "86box.cfg")) as f:
                    cfg = f.read()
                report("files", got == ([999, 1000, 1001], None) and "says nothing" in log
                       and "could not be opened" in log and "hdd_01_health = disk.health" in cfg, got)
            elif name == "esdi":
                run_bios(g, "esdi", (32, 64, 58), report)  # as its BIOS counts
            else:
                run_scsi(g, name, 1, image, report)
            m.stop()

        print("%d case(s) failed: %s" % (len(failed), ", ".join(failed)) if failed else "all cases passed")
        return 1 if failed else 0
    except (HarnessError, OSError, ValueError, KeyError, subprocess.CalledProcessError) as err:
        print("harness: %s" % err, file=sys.stderr)
        return 2
    finally:
        if m is not None:
            m.stop()
        shutil.rmtree(workdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
