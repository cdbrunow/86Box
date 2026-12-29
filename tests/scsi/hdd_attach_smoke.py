#!/usr/bin/env python3
"""End-to-end smoke test of automation's `hdd attach` and `hdd detach`.

A headless machine boots hdd_attach_guest.asm from a floppy, which sends SCSI
commands through the card's own registers, so what is checked is what a guest
sees when a disk comes or goes while it runs. On three machines, each with a
disk at id 0 from the start:

    aha1542    vli486sv2g with an AHA-1542CF
    aha1640    a PS/2 Model 55 SX with an AHA-1640, beside its own ESDI disk
    ibm        a PS/2 Model 80 with IBM's SCSI card

these cases, which go on from one another:

    empty      nothing answers at id 1
    attach     a disk put in there answers INQUIRY, then a unit attention (29h),
               once, then tells its size and gives its data
    sense      a disk that is asked REQUEST SENSE first says it that way, once
    write      what the guest wrote is in the image once the disk is out, and
               nothing answers any more
    other      another disk in its place: a unit attention, its size, its data
    busy       a disk taken out and put back 200 times over while the guest reads
               it without a pause: 86Box goes on, every read that ended well has
               the right data, and after each time the disk is read again
    reset      `reset hard` keeps the disk that was put in, with no unit
               attention, and leaves out the one from 86box.cfg that was taken
               out
    config     86box.cfg says what it did

and on the first of them:

    errors     each one
    sound      a disk with a sound profile is heard on `hdd` while it is in
    stuck      (another machine, with a Trantor T130B, whose registers the test
               works itself) a disk left in the middle of its data: `busy` after
               half a second, the disk as it was; its command goes on to its end,
               and then it comes out

How to run
----------
    python3 tests/scsi/hdd_attach_smoke.py \\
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
sys.path.insert(0, os.path.join(HERE, "..", "device"))
sys.path.insert(0, os.path.join(HERE, "..", "machine"))
import ps2_setup as ps2  # noqa: E402
from serial_cut_smoke import assemble, boot, write_config  # noqa: E402
from char_modem_dial_smoke import F1, HarnessError, Machine, tail  # noqa: E402

BANNER = "HDDATTACH READY"
REQUEST, RESULT, DATA = 0x9000, 0x9020, 0x20000
WELL, NOBODY, CHECK = 0, 1, 2
ATTENTION = (6, 0x29)
TUR = bytes(6)
SENSE = bytes((3, 0, 0, 0, 18, 0))
INQUIRY = bytes((0x12, 0, 0, 0, 36, 0))
CAPACITY = bytes((0x25,) + (0,) * 9)
ROUNDS = 200
SMALL, LARGE = (32, 8, 64), (32, 16, 64)  # sectors, heads, cylinders


def rw(op, block, count):
    return struct.pack(">BBIBHB", op, 0, block, 0, count, 0)


def fill(letter):
    return bytes((letter,)) * 2


def make_disk(path, geometry, letter):
    """A raw image, all of it this letter."""
    with open(path, "wb") as f:
        f.write(bytes((letter,)) * (math.prod(geometry) * 512))


class Guest:
    def __init__(self, machine):
        self.m = machine

    def ask(self, line):
        reply = self.m.request(line)
        if not reply.get("ok"):
            raise HarnessError("%s: %s" % (line, reply.get("error")))
        return reply

    def start(self, go, scsi_id, cdb, length=0, word=b"\0\0"):
        self.ask("memw 0x%x %s" % (REQUEST + 1, (struct.pack("<BBBH2s", 0, scsi_id, len(cdb), length, word)
                                                 + cdb.ljust(12, b"\0")).hex()))
        self.ask("memw 0x%x %02x" % (REQUEST, go))

    def wait(self):
        deadline = time.monotonic() + 20
        while self.ask("memr 0x%x 1" % REQUEST)["data"] != "00":
            if time.monotonic() > deadline:
                raise HarnessError("the guest's command never ended")
            time.sleep(0.005)

    def do(self, scsi_id, cdb, length=0):
        """Send one command: how it ended, or its sense key and code."""
        self.start(1, scsi_id, cdb, length)
        self.wait()
        got = bytes.fromhex(self.ask("memr 0x%x 32" % (RESULT + 16))["data"])
        if got[0] == CHECK:
            return got[2 + 2] & 0x0F, got[2 + 12]
        if got[0] > CHECK:
            raise HarnessError("command %s: the card said 0x%02x" % (cdb.hex(), got[1]))
        return got[0]

    def data(self, count):
        return bytes.fromhex(self.ask("memr 0x%x %d" % (DATA, count))["data"])

    def counts(self):
        """Commands sent, ended well, unanswered, and with the wrong data."""
        return struct.unpack("<IIII", bytes.fromhex(self.ask("memr 0x%x 16" % RESULT)["data"]))

    def blocks(self, scsi_id):
        """What READ CAPACITY says."""
        how = self.do(scsi_id, CAPACITY, 8)
        return struct.unpack(">II", self.data(8)) if how == WELL else how

    def read(self, scsi_id, block, count=1):
        """The first and last two bytes of a read, or how it ended."""
        self.ask("memw 0x%x 0000" % DATA)
        self.ask("memw 0x%x 0000" % (DATA + count * 512 - 2))
        how = self.do(scsi_id, rw(0x28, block, count), count * 512)
        return self.data(2) + self.data(count * 512)[-2:] if how == WELL else how

    def attach(self, n, scsi_id, geometry, path, sound=""):
        return self.ask("hdd attach %d 0:%02d %d,%d,%d%s %s" % (n, scsi_id, *geometry, sound, path))


def files(m):
    return {d["index"] + 1: os.path.basename(d["file"]) for d in m.request("info")["hdd"]}


def run(g, name, first, disks, report):
    """The cases of one machine; `first` is the number of the disk at id 0."""
    small, large = disks
    n = first + 1
    last = math.prod(SMALL) - 1

    got = [g.do(1, TUR), g.do(0, TUR), g.read(0, 3)]
    report(name + " empty", got == [NOBODY, WELL, fill(0x41) * 2], got)

    reply = g.attach(n, 1, SMALL, small)
    got = [reply["disk"], g.do(1, INQUIRY, 36), g.data(1)[0], g.do(1, TUR), g.do(1, TUR), g.blocks(1),
           g.read(1, last), g.read(1, 0, 8), g.read(0, 3)]
    report(name + " attach", got == [n, WELL, 0, ATTENTION, WELL, (last, 512), fill(0x42) * 2, fill(0x42) * 2,
                                     fill(0x41) * 2] and files(g.m)[n] == "small.img", got)

    reply = g.ask("hdd detach %d" % n)
    got = [reply["disk"], g.do(1, TUR), n in files(g.m)]
    g.attach(n, 1, SMALL, small)
    how = g.do(1, SENSE, 18)
    sense = g.data(18)
    got += [how, sense[2] & 0x0F, sense[12], g.do(1, TUR)]
    report(name + " sense", got == [n, NOBODY, False, WELL, 6, 0x29, WELL], got)

    g.ask("memw 0x%x %s" % (DATA, (b"CD" * 256).hex()))
    got = [g.do(1, rw(0x2A, 100, 1), 512), g.read(1, 100)]
    g.ask("hdd detach %d" % n)
    with open(small, "rb") as f:
        f.seek(100 * 512)
        got += [f.read(512) == b"CD" * 256, os.path.getsize(small), g.do(1, TUR), g.read(1, 0)]
    report(name + " write", got == [WELL, b"CDCD", True, (last + 1) * 512, NOBODY, NOBODY], got)

    g.attach(n, 1, LARGE, large)
    got = [g.do(1, rw(0x28, 0, 1), 512), g.blocks(1), g.read(1, 5)]
    report(name + " other", got == [ATTENTION, (math.prod(LARGE) - 1, 512), fill(0x43) * 2], got)

    g.start(2, 1, rw(0x28, 0, 64), 0x8000, fill(0x43))
    stalled = 0
    for _ in range(ROUNDS):
        g.ask("hdd detach %d" % n)
        good = g.counts()[1]
        g.attach(n, 1, LARGE, large)
        deadline = time.monotonic() + 10
        while g.counts()[1] <= good + 1 and time.monotonic() < deadline:
            time.sleep(0.002)
        stalled += g.counts()[1] <= good + 1
    g.ask("memw 0x%x 01" % (REQUEST + 1))
    g.wait()
    sent, good, nobody, wrong = g.counts()
    report(name + " busy", stalled == 0 and wrong == 0 and nobody > 0 and g.read(1, 5) == fill(0x43) * 2,
           "%d reads, %d right, %d wrong, %d with nobody there, %d time(s) not read again"
           % (sent, good - wrong, wrong, nobody, stalled))

    g.ask("hdd detach %d" % first)
    g.ask("reset hard")
    start(g.m, name != "aha1542")
    got = [g.do(0, TUR), g.do(1, TUR), g.read(1, 5), sorted(f for f in files(g.m).values() if f != "esdi.img")]
    report(name + " reset", got == [NOBODY, WELL, fill(0x43) * 2, ["large.img"]], got)


def run_errors(g, workdir, small, large, first_path, report):
    absent = os.path.join(workdir, "absent.img")
    usage = "usage: hdd attach"
    unloadable = "cannot load the image; the log says why"
    empty_vhd = os.path.join(workdir, "bad.vhd")
    with open(empty_vhd, "wb") as f:
        f.write(bytes(4096) + b"conectix" + bytes(504))
    dotted = "./" + os.path.relpath(small + ".copy")  # 86Box takes no name that starts with a dot
    shutil.copy(small, small + ".copy")
    wrong = []
    for line, want in (
            ("hdd", usage), ("hdd attach", usage), ("hdd detach", usage), ("hdd eject 1", usage),
            ("hdd attach 3 0:02 32,8,64", usage), ("hdd attach 3 2 32,8,64 " + small, usage),
            ("hdd attach 3 0:16 32,8,64 " + small, usage), ("hdd attach 3 0:02 32,8 " + small, usage),
            ("hdd attach 3 0:02 0,8,64 " + small, usage), ("hdd attach 3 0:02 32,8,64x " + small, usage),
            ("hdd attach 0 0:02 32,8,64 " + small, "no such hard disk"),
            ("hdd attach 89 0:02 32,8,64 " + small, "no such hard disk"),
            ("hdd attach 2 0:02 32,8,64 " + small, "that disk is in use"),
            ("hdd attach 3 1:02 32,8,64 " + small, "no such bus"),
            ("hdd attach 3 0:01 32,8,64 " + small, "that id is taken"),
            ("hdd attach 3 0:02 32,8,64 " + absent, unloadable),
            ("hdd attach 3 0:02 32,16,64 " + large, unloadable),
            ("hdd attach 3 0:02 32,8,64 " + empty_vhd, unloadable),
            ("hdd attach 3 0:02 32,8,64 " + workdir, unloadable),
            ("hdd attach 3 0:02 32,8,64 " + dotted, unloadable),
            ("hdd detach 3", "no such hard disk"), ("hdd detach x", "no such hard disk"),
            ("hdd detach 4", "not a SCSI disk")):
        got = g.m.request(line)
        if got.get("ok") or not got.get("error", "").startswith(want):
            wrong.append("%s: %s" % (line, got))
    if os.path.exists(absent):
        wrong.append("the missing image was made")
    if set(files(g.m)) != {2, 4}:
        wrong.append("the disks are %s" % files(g.m))
    # A path with a space, and disk 1's own image, which is free again.
    spaced = os.path.join(workdir, "a disk.img")
    shutil.copy(first_path, spaced)
    g.attach(3, 2, SMALL, spaced)
    if [g.do(2, TUR), g.read(2, 0)] != [ATTENTION, fill(0x41) * 2]:
        wrong.append("the disk with a space in its name isn't read")
    g.ask("hdd detach 3")
    report("errors", not wrong, "; ".join(wrong) or "each as it should be")


def level(m):
    return m.request("audio level 300")["streams"].get("hdd", {}).get("peak_db", -120.0)


def run_sound(g, small, report):
    g.ask("audio start")
    time.sleep(1)
    got = [level(g.m)]
    g.attach(3, 2, SMALL, small, ",tone")
    time.sleep(1.5)
    got.append(level(g.m))
    g.ask("hdd detach 3")
    time.sleep(1.5)
    got.append(level(g.m))
    g.attach(3, 2, SMALL, small)
    time.sleep(1)
    got.append(level(g.m))
    g.ask("hdd detach 3")
    g.ask("audio stop")
    report("sound", got[1] > -30 and max(got[0], got[2], got[3]) < -90,
           "peaks before, in, out, in without a profile: %s dBFS" % got)


def make_assets(folder):
    """A sound profile whose spindle is a tone."""
    hdd = os.path.join(folder, "sounds", "hdd")
    os.makedirs(hdd)
    pcm = b"".join(struct.pack("<h", int(12000 * math.sin(math.pi * i / 24))) for i in range(4800))
    with open(os.path.join(hdd, "tone.wav"), "wb") as f:
        f.write(struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + len(pcm), b"WAVE", b"fmt ", 16, 1, 1, 48000, 96000, 2,
                            16, b"data", len(pcm)) + pcm)
    with open(os.path.join(hdd, "hdd_audio_profiles.cfg"), "w") as f:
        f.write('[Profile "0"]\nname = None\ninternal_name = none\n\n[Profile "1"]\nname = Tone\n'
                "internal_name = tone\nrpm = 3600\nspindlemotor_loop_file = assets/sounds/hdd/tone.wav\n"
                "spindlemotor_loop_volume = 1.0\n")


class T130B:
    """A 5380's registers, worked over the socket: SEL, ACK and DBP by hand."""

    def __init__(self, g):
        self.g = g

    def out(self, reg, value):
        self.g.ask("iow 0x%x 1 %d" % (0x358 + reg, value))

    def phase(self):
        """Wait for REQ; C/D, I/O and MSG."""
        for _ in range(200):
            bus = self.g.ask("ior 0x35c 1")["values"][0]
            if bus & 0x20:
                return bus & 0x1C
        raise HarnessError("the bus stopped: 0x%02x" % bus)

    def select(self, scsi_id):
        self.out(0, 0x80 | 1 << scsi_id)
        self.out(1, 0x05)
        self.out(1, 0x00)

    def send(self, data):
        for byte in data:
            self.phase()
            self.out(0, byte)
            self.out(1, 0x11)
            self.out(1, 0x00)

    def take(self):
        self.phase()
        byte = self.g.ask("ior 0x358 1")["values"][0]
        self.out(1, 0x10)
        self.out(1, 0x00)
        return byte


def run_stuck(g, report):
    bus = T130B(g)
    bus.select(0)
    bus.send(INQUIRY)
    first = bus.phase(), bus.take()
    before = g.ask("status")["ms"]
    refused = g.m.request("hdd detach 1").get("error")
    took = g.ask("status")["ms"] - before
    rest = 0
    while bus.phase() == 0x04 and rest < 64:
        bus.take()
        rest += 1
    ends = bus.take(), bus.take()
    for _ in range(20):  # the disk lets go of the bus
        if not g.ask("ior 0x35c 1")["values"][0] & 0x40:
            break
    out = g.m.request("hdd detach 1")
    bus.select(0)
    gone = not g.ask("ior 0x35c 1")["values"][0] & 0x40
    got = [first, refused, rest > 30, ends, out.get("ok"), gone]
    report("stuck", got == [(0x04, 0), "busy", True, (0, 0), True, True] and 450 <= took <= 700,
           "%s, after %d ms" % (got, took))


def start(m, is_ps2):
    if not is_ps2:
        boot(m, BANNER)
        return
    deadline = time.monotonic() + 240
    pressed = 0.0
    while time.monotonic() < deadline:
        text = "\n".join(m.screen())
        if BANNER in text:
            return
        if "16" in text and time.monotonic() - pressed > 3:  # 162: the SCSI card has no list of its disks
            m.press(F1)
            pressed = time.monotonic()
        time.sleep(0.5)
    raise HarnessError("the guest never started; screen: %s" % tail(m.screen()))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--86box", dest="exe", required=True)
    parser.add_argument("--rompath")
    parser.add_argument("--nasm", default="nasm")
    parser.add_argument("--only", help="one machine: aha1542, aha1640, ibm or stuck")
    args = parser.parse_args()

    if not shutil.which(args.nasm):
        print("%s isn't installed" % args.nasm, file=sys.stderr)
        return 2

    failed = []

    def report(name, ok, got):
        print("%s %s: %s" % ("PASS" if ok else "FAIL", name, got), flush=True)
        if not ok:
            failed.append(name)

    workdir = tempfile.mkdtemp(prefix="hddattach-")
    assets = os.path.join(workdir, "assets")
    make_assets(assets)
    m = None
    try:
        for card, name in enumerate(("aha1542", "aha1640", "ibm", "stuck")):
            if args.only not in (None, name):
                continue
            vmdir = os.path.join(workdir, name)
            os.mkdir(vmdir)
            paths = [os.path.join(vmdir, n + ".img") for n in ("first", "small", "large", "esdi")]
            for path, geometry, letter in zip(paths, (SMALL, SMALL, LARGE, (26, 6, 762)), b"ABCD"):
                make_disk(path, geometry, letter)
            floppy = assemble(args.nasm, os.path.join(HERE, "hdd_attach_guest.asm"), vmdir)
            with open(floppy, "r+b") as f:
                f.seek(4)
                f.write(bytes((card % 3,)))

            # 86Box writes its keys with spaces round the =, this file has none.
            first = 2 if name == "aha1640" else 1
            keys = ["hdd_%02d_parameters=32, 8, 64, 0, scsi" % first, "hdd_%02d_scsi_location=0:00" % first,
                    "hdd_%02d_fn=%s" % (first, paths[0])]
            if name == "aha1542":
                write_config(vmdir, floppy, [], [
                    "[Storage controllers]", "scsicard_1 = aha154xcf", "hdc_1 = ide_isa", "",
                    "[Adaptec AHA-154xCF #1]", "base = 0330", "bios_addr = 00000", "",
                    "[Hard disks]", *keys, "hdd_04_parameters = 17, 4, 100, 0, ide", "hdd_04_ide_channel = 0:0",
                    "hdd_04_fn = " + paths[3], ""])
            elif name == "aha1640":
                ps2.write_config(vmdir, ps2.model_55sx(vmdir, {1: ps2.AHA1640}), floppy, [], [
                    "[Storage controllers]", "hdc_1 = internal", "scsicard_1 = aha1640", "",
                    "[Hard disks]", "hdd_01_parameters = 26, 6, 762, 0, esdi", "hdd_01_esdi_channel = 0",
                    "hdd_01_fn = " + paths[3], *keys, ""])
            elif name == "ibm":
                ps2.write_config(vmdir, ps2.model_80(vmdir, {1: ps2.SPOCK}), floppy, [], [
                    "[Storage controllers]", "scsicard_1 = spock", "", "[Hard disks]", *keys, ""])
            else:
                write_config(vmdir, floppy, [], ["[Storage controllers]", "scsicard_1 = t130b", "",
                                                 "[Hard disks]", *keys, ""])

            m = Machine(args.exe, args.rompath, vmdir, lambda s: None, assets)
            m.start()
            g = Guest(m)
            if name == "stuck":
                time.sleep(5)  # the card is worked from here, the guest isn't needed
                run_stuck(g, report)
                m.stop()
                continue
            start(m, name != "aha1542")
            run(g, name, first, paths[1:3], report)
            if name == "aha1542":
                run_errors(g, vmdir, paths[1], paths[2], paths[0], report)
                run_sound(g, paths[1], report)
            m.stop()
            with open(os.path.join(vmdir, "86box.cfg")) as f:
                cfg = f.read()
            kept = all(key.replace("=", " = ", 1).replace(vmdir + os.sep, "") in cfg for key in keys)
            more = "hdd_%02d_" % (first + 1) in cfg
            report(name + " config", kept and not more, "the disk from the start is %s, the other is %s"
                   % ("there" if kept else "lost", "there too" if more else "not"))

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
