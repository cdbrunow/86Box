#!/usr/bin/env python3
"""End-to-end smoke test of automation's `pccard` and of a PC Card on VDE.

A headless machine (vli486sv2g with the PC Card controller, both sockets empty)
boots pccard_guest.asm from a floppy. The guest does the port and memory
accesses this file asks for, so what is checked is what a guest sees: each
socket's status, a card's name in its attribute memory, its station address.

    empty   nothing in either socket, for the guest and in `panel`
    in      a 3C589D goes into A while the guest runs: a card detect change,
            its name and its `mac`; `powered` once the guest powers it
    same    the same card asked for again changes nothing; with another `mac`
            it goes out, the socket is empty for a while, and it comes back
            with the new one
    net     a frame each way over a `vde_switch`, to a machine with an NE2000;
            `read` and `write` show it; `net connect 4 off` stops it, `on`
            brings it back
    swap    an APA-1460 asked for: the 3C589D out, the socket seen empty, the
            APA-1460 in
    tape    a tape drive on the card's SCSI bus answers INQUIRY; the card out
            and in again, it does so again
    both    a card in B while A has one; `net connect 5`
    reset   `reset hard` keeps the cards that were asked for last
    resets  `reset hard` again and again, the cards put in while the machine
            runs just before it, with each kind of card in A and in B
    out     both out; taking a card out of an empty socket is no error
    errors  each one, on this machine and on one with no controller
    config  86box.cfg still has `vde` and its switch for both sockets, and no
            card in them
    novde   (another machine, which finds no libvdeplug) a card on `vde` has no
            link, SLiRP's neither, and the log says so

How to run
----------
    python3 tests/pcmcia/pccard_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The build needs automation (-D AUTOMATION=ON) and VDE (libvdeplug-dev); `nasm`
and `vde_switch` (package vde2) must be on PATH. Prints one PASS/FAIL line per
case; exits 0 when all pass, 1 when any fails, 2 when the harness itself can't
run.
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "device"))
sys.path.insert(0, os.path.join(HERE, "..", "network"))
import net_latch_smoke as latch  # noqa: E402
from serial_cut_smoke import assemble, boot, write_config  # noqa: E402
from char_modem_dial_smoke import HarnessError, Machine  # noqa: E402

BANNER = "PCCARD READY"
OUTB, OUTW, INB, INW, READ, WRITE = range(1, 7)
GO, COUNT, LIST = 0x9000, 0x9002, 0x9010
SWAP = 6.0     # seconds for the 2 emulated ones between two cards, with room
MAC1, MAC2 = "12:34:56", "ab:cd:ef"
NIC = ("3Com Corporation", "3C589D")
SCSI = ("Adaptec, Inc.", "APA-1460 SCSI Host Adapter")


class Guest:
    """The machine under test and the drivers for what is in its sockets."""

    def __init__(self, machine):
        self.m = machine

    def ask(self, line):
        """A request that must be answered with ok."""
        reply = self.m.request(line)
        if not reply.get("ok"):
            raise HarnessError("%s: %s" % (line, reply.get("error")))
        return reply

    def do(self, ops):
        """Have the guest do (op, port, value)s; the values read."""
        data = b"".join(struct.pack("<HHH", *op) for op in ops)
        self.ask("memw 0x%x %s" % (LIST, data.hex()))
        self.ask("memw 0x%x %s" % (COUNT, struct.pack("<H", len(ops)).hex()))
        self.ask("memw 0x%x 01" % GO)
        deadline = time.monotonic() + 10
        while self.ask("memr 0x%x 1" % GO)["data"] != "02":
            if time.monotonic() > deadline:
                raise HarnessError("the guest never finished its list")
            time.sleep(0.005)
        got = bytes.fromhex(self.ask("memr 0x%x %d" % (LIST, len(data)))["data"])
        return [struct.unpack("<HHH", got[i:i + 6])[2] for i in range(0, len(got), 6)
                if got[i] in (INB, INW, READ)]

    # The controller, at 3E0h.
    def reg(self, s, r):
        return self.do([(OUTB, 0x3E0, s * 0x40 + r), (INB, 0x3E1, 0)])[0]

    def set_regs(self, s, pairs):
        ops = []
        for r, v in pairs:
            ops += [(OUTB, 0x3E0, s * 0x40 + r), (OUTB, 0x3E1, v)]
        self.do(ops)

    def present(self, s):
        """Whether both card detect lines say that there is a card."""
        return self.reg(s, 0x01) & 0x0C == 0x0C

    def attr(self, s):
        """Where the guest has socket s's attribute memory, from D000h."""
        return s * 0x4000

    def power(self, s):
        """Power the card and open windows: 16 KB of attribute memory, and
        its ports (300h, or 340h for A's SCSI card; 320h for B)."""
        page = 0xD0 + s * 4
        off = -page & 0x3FFF
        self.set_regs(s, [(0x02, 0x90), (0x03, 0x60),
                          (0x10, page), (0x11, 0), (0x12, page + 3), (0x13, 0),
                          (0x14, off & 0xFF), (0x15, off >> 8 | 0x40), (0x06, 0x01)])

    def ports(self, s, first, count):
        last = first + count - 1
        self.set_regs(s, [(0x08, first & 0xFF), (0x09, first >> 8), (0x0A, last & 0xFF), (0x0B, last >> 8),
                          (0x06, 0x41)])

    def off(self, s):
        self.set_regs(s, [(0x06, 0), (0x03, 0), (0x02, 0)])

    def name(self, s):
        """The maker and product in the card's CIS (CISTPL_VERS_1)."""
        cis = bytes(self.do([(READ, self.attr(s) + 2 * i, 0) for i in range(120)]))
        i = 0
        while i + 1 < len(cis) and cis[i] != 0xFF:
            if cis[i] == 0:
                i += 1
                continue
            if cis[i] == 0x15:
                body = cis[i + 4:i + 2 + cis[i + 1]]
                return tuple(p.decode("latin-1") for p in body.split(b"\0")[:2])
            i += 2 + cis[i + 1]
        return ()

    def panel(self, s):
        return self.ask("panel")["pccard"][s]

    def wait_card(self, s, card, timeout=SWAP):
        """Poll `panel` until socket s has this card; whether it did."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.panel(s)["card"] == card:
                return True
            time.sleep(0.02)
        return False

    # A 3C589D in socket s, its ports at 300h.
    def el3_start(self, s):
        """Configure the card; its station address as in its EEPROM."""
        self.power(s)
        self.ports(s, 0x300, 16)
        self.do([(WRITE, self.attr(s) + 0x200, 1)])
        words = []
        for w in range(3):
            self.do([(OUTW, 0x30E, 0x0800), (OUTW, 0x30A, 0x80 | w)])
            time.sleep(0.02)
            words += self.do([(INW, 0x30C, 0)])
        mac = b"".join(struct.pack(">H", w) for w in words)
        ops = [(OUTW, 0x304, 0x0001), (OUTW, 0x306, 0x0000), (OUTW, 0x308, 0x3F00)]    # on, 10BASE-T
        ops += [(OUTW, 0x30E, 0x0802)] + [(OUTB, 0x300 + i, b) for i, b in enumerate(mac)]
        ops += [(OUTW, 0x30E, 0x0804), (OUTW, 0x30A, 0x00C0)]                          # link beat, jabber
        ops += [(OUTW, 0x30E, 0x0801), (OUTW, 0x30E, 0x8005),                          # its own, broadcasts
                (OUTW, 0x30E, 0x2000), (OUTW, 0x30E, 0x4800)]                          # receive, send
        self.do(ops)
        return ":".join("%02x" % b for b in mac)

    def el3_send(self, mac):
        frame = b"\xff" * 6 + bytes.fromhex(mac.replace(":", "")) + b"\x88\xb5" + b"\x5a" * 46
        ops = [(OUTW, 0x300, len(frame)), (OUTW, 0x300, 0)]
        ops += [(OUTW, 0x300, w) for w in struct.unpack("<%dH" % (len(frame) // 2), frame)]
        self.do(ops)

    def el3_drop(self):
        """Take in what was received; how many frames there were."""
        n = 0
        while self.do([(INW, 0x308, 0)])[0] & 0x07FF and n < 20:
            self.do([(OUTW, 0x30E, 0x4000)])
            time.sleep(0.02)
            n += 1
        return n

    # An APA-1460 in socket s, its AIC-6360 at 340h.
    def inquiry(self, s, target):
        """The maker and model a SCSI device gives."""
        self.power(s)
        self.ports(s, 0x340, 32)
        self.do([(WRITE, self.attr(s) + 0x2000, 0x09)])
        self.do([(OUTB, 0x340, 0), (OUTB, 0x341, 0x80), (OUTB, 0x342, 0x04), (OUTB, 0x345, 7 << 4 | target),
                 (OUTB, 0x340, 0x40)])
        cdb = [0x12, 0, 0, 0, 36, 0]
        data = b""
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            sig, stat = self.do([(INB, 0x343, 0), (INB, 0x34C, 0)])
            if stat & 0x80:
                raise HarnessError("no SCSI device answered at %d" % target)
            if not sig & 0x02:                      # no REQ
                if data and not sig & 0x04:         # done, the bus is free
                    return data[8:16].decode("latin-1").strip(), data[16:32].decode("latin-1").strip()
                continue
            phase = sig & 0xE0
            byte = 0
            if phase == 0x80:
                byte = cdb.pop(0)
            got, = self.do([(OUTB, 0x343, phase), (INB, 0x347, 0), (OUTB, 0x346, byte),
                            (OUTB, 0x343, phase | 1), (OUTB, 0x343, phase)])
            if phase == 0x40:
                data += bytes([got])
        raise HarnessError("INQUIRY never ended")


def pcmcia(switch):
    """The sockets' section. 86Box writes keys with spaces around the `=`; here
    there are none, so that the config case fails if it never wrote the file."""
    lines = ["[PCMCIA]", "controller=1"]
    for s in "ab":
        lines += ["socket_%s_net_type=vde" % s, "socket_%s_net_host=%s" % (s, switch)]
    return lines + [""]


def run(g, other, report):
    """Every case but the ones that need the machine off, or another one."""
    ask = g.ask
    empty = {"card": "none", "powered": False, "read": False, "write": False}
    states = [g.panel(s) for s in (0, 1)]
    report("empty", states == [dict(empty, socket=n) for n in "ab"] and not g.present(0) and not g.present(1),
           "panel says %s" % states)

    g.reg(0, 0x04)
    reply = ask("pccard insert a 3c589d " + MAC1)
    came = g.wait_card(0, "3c589d", 1.0)
    changed = g.reg(0, 0x04) & 0x08
    before = g.panel(0)["powered"]
    g.power(0)
    after = g.panel(0)["powered"]
    name = g.name(0)
    mac = g.el3_start(0)
    report("in", came and changed and g.present(0) and not before and after and name == NIC and
           mac == "00:20:af:" + MAC1 and (reply["socket"], reply["card"]) == ("a", "3c589d") and "ms" in reply,
           "%s; card detect change %s; powered %s, then %s; %s" % (" ".join(name), bool(changed), before, after, mac))

    g.reg(0, 0x04)
    ask("pccard insert a 3c589d " + MAC1)
    ask("pccard insert a 3c589d")
    time.sleep(0.5)
    still = g.panel(0)["card"] == "3c589d" and not g.reg(0, 0x04) & 0x08
    ask("pccard insert a 3c589d " + MAC2)
    gone = g.wait_card(0, "none", 1.0) and not g.present(0)
    back = g.wait_card(0, "3c589d") and g.present(0)
    mac = g.el3_start(0)
    report("same", still and gone and back and mac == "00:20:af:" + MAC2,
           "same address: %s; another: %s, then %s" % ("nothing" if still else "a change",
                                                       "out" if gone else "still in", mac))

    def shows(which, seconds=1.0):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if g.panel(0)[which]:
                return True
            time.sleep(0.05)
        return False

    def quiet():
        time.sleep(0.5)
        g.panel(0)
        other.light()
        g.el3_drop()

    def exchange():
        """Whether a frame out, and one in, got there and showed."""
        quiet()
        g.el3_send(mac)
        sent = shows("write"), other.wait_light(0)
        quiet()
        other.send()
        return sent + (shows("read"), g.el3_drop() == 1)

    plugged = exchange()
    off = ask("net connect 4 off")["connected"]
    unplugged = exchange()
    on = ask("net connect 4 on")["connected"]
    again = exchange()
    report("net", all(plugged) and not any(unplugged) and all(again) and (off, on) == (False, True),
           "sent, arrived there, received, arrived here: %s; unplugged %s; plugged in %s"
           % (plugged, unplugged, again))

    g.off(0)
    g.reg(0, 0x04)
    ask("pccard insert a apa1460")
    gone = g.wait_card(0, "none", 1.0) and not g.present(0)
    back = g.wait_card(0, "apa1460") and g.present(0)
    g.power(0)
    name = g.name(0)
    refused = g.m.request("net connect 4").get("error")
    report("swap", gone and back and name == SCSI and refused == "no such network card",
           "%s, then %s" % ("the socket empty" if gone else "never empty", " ".join(name)))

    first = g.inquiry(0, 4)
    ask("pccard remove a")
    gone = g.wait_card(0, "none", 1.0)
    ask("pccard insert a apa1460")
    back = g.wait_card(0, "apa1460")
    second = g.inquiry(0, 4)
    report("tape", gone and back and first == second and first[0] == "ARCHIVE",
           "%s; out and in again: %s" % (" ".join(first), " ".join(second)))

    ask("pccard insert b 3c589d " + MAC1)
    both = g.wait_card(1, "3c589d", 1.0) and g.panel(0)["card"] == "apa1460"
    g.power(1)
    names = g.name(0), g.name(1)
    five = ask("net connect 5")["connected"]
    report("both", both and names == (SCSI, NIC) and five, "A: %s; B: %s" % tuple(" ".join(n) for n in names))

    ask("pccard remove a")
    ask("pccard insert a 3c589d " + MAC2)
    ask("reset hard")
    boot(g.m, BANNER)
    cards = [g.panel(s)["card"] for s in (0, 1)]
    mac = g.el3_start(0)
    report("reset", cards == ["3c589d", "3c589d"] and g.present(1) and mac == "00:20:af:" + MAC2,
           "after it: %s, A's address %s" % (", ".join(cards), mac))

    lost = []
    pairs = [("apa1460", "3c589d"), ("3c589d", "apa1460"), ("te100pc16", "3c589d"), ("3c589d", "te100pc16"),
             ("3c589d", "3c589d")]
    for pair in pairs:
        for s, card in enumerate(pair):
            ask("pccard remove " + "ab"[s])
            if not g.wait_card(s, "none", 1.0):
                lost.append("%s never emptied" % "AB"[s])
            ask("pccard insert %s %s" % ("ab"[s], card))
            if not g.wait_card(s, card):
                lost.append("%s never went into %s" % (card, "AB"[s]))
            g.power(s)
        for _ in range(2):
            ask("reset hard")
            boot(g.m, BANNER)
            now = tuple(g.panel(s)["card"] for s in (0, 1))
            if now != pair or not g.present(0) or not g.present(1):
                lost.append("%s and %s became %s and %s" % (pair + now))
    report("resets", not lost, "; ".join(lost) or "%d, the cards still there" % (2 * len(pairs)))

    said = [ask("pccard remove " + s)["card"] for s in "ab"]
    gone = g.wait_card(0, "none", 1.0) and g.wait_card(1, "none", 1.0) and not g.present(0) and not g.present(1)
    said.append(ask("pccard remove a")["card"])
    report("out", gone and said == ["none"] * 3, "both sockets empty: %s" % gone)

    usage = "usage: pccard insert <a|b> <card> [<mac>]"
    wrong = []
    for line, want in (
            ("pccard", usage), ("pccard insert a", usage), ("pccard remove", usage), ("pccard remove a 3c589d", usage),
            ("pccard eject a", usage), ("pccard insert c 3c589d", "no such socket"),
            ("pccard remove ab", "no such socket"), ("pccard insert a none", "no such PC Card"),
            ("pccard insert a 3c509b", "no such PC Card"), ("pccard insert a compactflash", "that card needs an image"),
            ("pccard insert a apa1460 " + MAC1, usage), ("pccard insert a 3c589d 12:34", usage),
            ("pccard insert a 3c589d 12-34-56", usage), ("net connect 4", "no such network card")):
        got = g.m.request(line)
        if got.get("ok") or not got.get("error", "").startswith(want):
            wrong.append("%s: %s" % (line, got))
    time.sleep(0.1)
    if [g.panel(s)["card"] for s in (0, 1)] != ["none", "none"]:
        wrong.append("a refused command put a card in")
    return wrong


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--86box", dest="exe", required=True)
    parser.add_argument("--rompath")
    parser.add_argument("--nasm", default="nasm")
    args = parser.parse_args()

    for tool in (args.nasm, "vde_switch"):
        if not shutil.which(tool):
            print("%s isn't installed" % tool, file=sys.stderr)
            return 2

    failed = []

    def report(name, ok, detail):
        print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail), flush=True)
        if not ok:
            failed.append(name)

    def machine(name, floppy, extra):
        vmdir = os.path.join(workdir, name)
        os.mkdir(vmdir)
        if extra is not None:
            write_config(vmdir, floppy, [], extra)
        else:
            latch.write_config(vmdir, floppy, switch, "00:00:02")
        m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
        machines.append(m)
        m.start()
        return m

    workdir = tempfile.mkdtemp(prefix="pccard-")
    switch = os.path.join(workdir, "switch")
    vde = None
    machines = []
    try:
        vde = subprocess.Popen(["vde_switch", "-s", switch], stdin=subprocess.PIPE,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        deadline = time.monotonic() + 10
        while not os.path.exists(os.path.join(switch, "ctl")):
            if time.monotonic() > deadline:
                raise HarnessError("vde_switch never made its socket")
            time.sleep(0.1)

        tape = os.path.join(workdir, "tape.tap")
        with open(tape, "wb") as f:
            f.write(b"\xff" * 4)
        floppy = assemble(args.nasm, os.path.join(HERE, "pccard_guest.asm"), workdir)
        sub = os.path.join(workdir, "other")
        os.mkdir(sub)
        latch_floppy = latch.build_floppy(args.nasm, sub)

        g = Guest(machine("guest", floppy, pcmcia(switch) + [
            "[Other removable devices]", "tape_01_parameters = 3, scsi",
            "tape_01_scsi_location = 0:04", "tape_01_image_path = " + tape, ""]))
        other = latch.Guest("other", machine("ne2000", latch_floppy, None))
        boot(g.m, BANNER)
        other.boot()
        wrong = run(g, other, report)
        g.m.stop()
        with open(os.path.join(workdir, "guest", "86box.cfg")) as f:
            cfg = f.read()

        bare = machine("bare", floppy, [])
        boot(bare, BANNER)
        for line in ("pccard insert a 3c589d", "pccard remove a"):
            got = bare.request(line)
            if got.get("error") != "no PC Card controller":
                wrong.append("with no controller, %s: %s" % (line, got))
        if "pccard" in bare.request("panel"):
            wrong.append("panel has pccard with no controller")
        report("errors", not wrong, "; ".join(wrong) or "each as it should be")

        kept = all("socket_%s_net_type = vde\n" % s in cfg and "socket_%s_net_host = %s\n" % (s, switch) in cfg
                   for s in "ab")
        report("config", kept and "socket_a = " not in cfg and "socket_b = " not in cfg,
               "both sockets' switches %s" % ("kept" if kept else "lost"))

        # A libvdeplug.so that can't be loaded, before the real one.
        lib = os.path.join(workdir, "lib")
        os.mkdir(lib)
        with open(os.path.join(lib, "libvdeplug.so"), "w") as f:
            f.write("not a library")
        path = os.environ.get("LD_LIBRARY_PATH")
        os.environ["LD_LIBRARY_PATH"] = lib + (":" + path if path else "")
        try:
            novde = machine("novde", floppy, pcmcia(switch)[:-1] + ["socket_a=3c589d", ""])
        finally:
            if path is None:
                del os.environ["LD_LIBRARY_PATH"]
            else:
                os.environ["LD_LIBRARY_PATH"] = path
        boot(novde, BANNER)
        linked = novde.request("net connect 4")
        with open(novde.log_path, errors="replace") as f:
            said = "socket_a_net_type is vde, but there is no VDE here" in f.read()
        report("novde", linked.get("connected") is False and said,
               "%s; %s" % ("no link" if linked.get("connected") is False else linked,
                           "the log says so" if said else "nothing in the log"))

        print("%d case(s) failed: %s" % (len(failed), ", ".join(failed)) if failed else "all cases passed")
        return 1 if failed else 0
    except (HarnessError, OSError, ValueError, KeyError, subprocess.CalledProcessError) as err:
        print("harness: %s" % err, file=sys.stderr)
        return 2
    finally:
        for m in machines:
            m.stop()
        if vde is not None:
            vde.terminate()
            vde.wait()
        shutil.rmtree(workdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
