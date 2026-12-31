#!/usr/bin/env python3
"""End-to-end smoke test of IBM's Micro Channel serial cards.

Headless PS/2s, their CMOS filled in as IBM's Reference Diskette would, boot
mca_serial_guest.asm from a floppy. It looks for a UART at each of Serial 1 to
8, sees which IRQ each raises, loops a byte through each and then has the ones
on IRQ 3 all interrupt at once.

    m55sx     a Model 55 SX with a Dual Async Adapter/A as Serial 2 and 3 and
              loopback plugs on both: both are 16550As on IRQ 3 beside the
              board's own Serial 1 on IRQ 4, both give their byte back, and
              both interrupts' bytes arrive
    cut       `serial cut` works on the card's ports
    off       the same machine with the card's enable bit 0: no port but the
              board's
    m80       a Model 80 with a Dual Async as Serial 8 and 4, a modem card as
              Serial 5 and a network card: every port is where its register
              says, the network card is in the place after them, and the BIOS
              has nothing to stop for
    lines     `serial lines` and the automation backend work on a card's port
    modem     the modem card, though its key names another device, answers ATZ
              and a call
    reset     after `reset hard` the BIOS puts them all back
    config    86box.cfg keeps the two keys
    isa       on a machine without the bus the key is none, and the log says so

How to run
----------
    python3 tests/device/mca_serial_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The build needs automation (-D AUTOMATION=ON); `nasm` must be on PATH. Prints
one PASS/FAIL line per case; exits 0 when all pass, 1 when any fails, 2 when
the harness itself can't run.
"""

import argparse
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "machine"))
import ps2_setup as ps2  # noqa: E402
from serial_cut_smoke import assemble, boot, write_config  # noqa: E402
from char_modem_dial_smoke import HarnessError, Machine, free_port, tail  # noqa: E402

BANNER = "MCASER READY"
SERIAL = (0x3F8, 0x2F8, 0x3220, 0x3228, 0x4220, 0x4228, 0x5220, 0x5228)
NIC = (0x627D, (0x01, 0x00, 0x02, 0x0A))  # a 3C529-TP at 200h
MODEM = "Standard Hayes-compliant Modem #4"
FIFO = 2


def ask(m, line):
    reply = m.request(line)
    if not reply.get("ok"):
        raise HarnessError("%s: %s" % (line, reply.get("error")))
    return reply


def start(m):
    """Wait for the guest. A set-up PS/2 starts with no key pressed."""
    deadline = time.monotonic() + 240
    while time.monotonic() < deadline:
        if BANNER in "\n".join(m.screen()):
            return
        time.sleep(0.5)
    raise HarnessError("the guest never started; screen: %s" % tail(m.screen()))


def found(m):
    """{serial: (IRQ, kind of UART, byte that came back, byte by interrupt)}"""
    data = bytes.fromhex(ask(m, "memr 0x8000 42")["data"])
    ports = {}
    for i in range(8):
        there, irqs, kind, back = data[4 * i:4 * i + 4]
        if there:
            ports[i + 1] = ({0x10: 4, 0x08: 3}.get(irqs, irqs), kind, back, data[32 + i])
    return ports, int.from_bytes(data[40:42], "little")


def devices(m):
    return {p["port"]: p["device"] for p in ask(m, "info")["serial"]}


class Uart:
    """A port's registers, worked from here."""

    def __init__(self, m, serial, divisor=96):
        self.m = m
        self.base = SERIAL[serial - 1]
        for reg, value in ((3, 0x80), (0, divisor), (1, 0), (3, 0x03), (2, 0x07), (4, 0x03)):
            self.out(reg, value)

    def out(self, reg, value):
        ask(self.m, "iow 0x%x 1 %d" % (self.base + reg, value))

    def get(self, reg):
        return ask(self.m, "ior 0x%x 1" % (self.base + reg))["values"][0]

    def send(self, data):
        for byte in data:
            while not self.get(5) & 0x20:
                pass
            self.out(0, byte)

    def read(self, want, limit):
        """What arrives, until `want` is in it."""
        got = b""
        deadline = time.monotonic() + limit
        while want not in got and time.monotonic() < deadline:
            if self.get(5) & 0x01:
                got += bytes((self.get(0),))
        return got


def run_modem(m, serial, listen_port, report):
    uart = Uart(m, serial)
    uart.send(b"\r")
    uart.read(b"nothing", 1)
    uart.send(b"ATZ\r")
    reset = uart.read(b"OK\r\n", 10)
    time.sleep(1)
    caller = socket.create_connection(("127.0.0.1", listen_port), 10)
    try:
        caller.settimeout(10)
        ring = uart.read(b"RING", 20)
        uart.send(b"ATA\r")
        connect = uart.read(b"CONNECT", 60)
        uart.read(b"\n", 5)
        time.sleep(1)
        uart.send(b"HELLO")
        heard = b""
        while b"HELLO" not in heard and len(heard) < 200:
            heard += caller.recv(100)
        caller.sendall(b"WORLD")
        said = uart.read(b"WORLD", 10)
    finally:
        caller.close()
    lost = uart.read(b"NO CARRIER", 20)
    report("modem", b"OK" in reset and b"RING" in ring and b"CONNECT" in connect and b"HELLO" in heard
           and b"WORLD" in said and b"NO CARRIER" in lost, [reset, ring, connect, heard, said, lost])


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--86box", dest="exe", required=True)
    parser.add_argument("--rompath")
    parser.add_argument("--nasm", default="nasm")
    args = parser.parse_args()

    if not shutil.which(args.nasm):
        print("%s isn't installed" % args.nasm, file=sys.stderr)
        return 2

    failed = []

    def report(name, ok, got):
        print("%s %s: %s" % ("PASS" if ok else "FAIL", name, got), flush=True)
        if not ok:
            failed.append(name)

    workdir = tempfile.mkdtemp(prefix="mcaserial-")
    m = None

    def machine(name, model, cards, ports, extra=()):
        vmdir = os.path.join(workdir, name)
        os.mkdir(vmdir)
        floppy = assemble(args.nasm, os.path.join(HERE, "mca_serial_guest.asm"), vmdir)
        if model is None:
            write_config(vmdir, floppy, ports, extra)
        else:
            ps2.write_config(vmdir, model(vmdir, cards), floppy, ports, extra)
        new = Machine(args.exe, args.rompath, vmdir, lambda s: None)
        new.start()
        return new

    plugs = ["serial2_device=loopback", "serial3_device=loopback", "mca_serial_1=ibm_dual_async"]
    # Without a disk the 55 SX's BIOS stops with 10480. The image is made.
    esdi = ["[Storage controllers]", "hdc_1 = internal", "", "[Hard disks]",
            "hdd_01_parameters = 26, 6, 100, 0, esdi", "hdd_01_esdi_channel = 0", "hdd_01_fn = esdi.img", ""]
    try:
        m = machine("m55sx", ps2.model_55sx, {1: ps2.dual_async(2, 3)}, plugs, esdi)
        start(m)
        got = found(m)
        report("m55sx", got[0] == {1: (4, FIFO, 0, 0), 2: (3, FIFO, 0x55, 0x32), 3: (3, FIFO, 0x55, 0x33)}
               and got[1] > 0 and devices(m) == {1: "none", 2: "loopback", 3: "loopback"}, got)

        uart, other = Uart(m, 2, 12), Uart(m, 3, 12)
        got = []
        for mask in (0, 1, 0):
            ask(m, "serial cut 2 %d" % mask)
            uart.send(b"x")
            other.send(b"y")
            got.append((uart.read(b"x", 1), other.read(b"y", 1)))
        report("cut", got == [(b"x", b"y"), (b"", b"y"), (b"x", b"y")], got)
        m.stop()

        m = machine("off", ps2.model_55sx, {1: ps2.dual_async(2, 3, on=False)}, plugs, esdi)
        start(m)
        got = found(m)
        report("off", got[0] == {1: (4, FIFO, 0, 0)} and set(devices(m)) == {1, 2, 3}, got)
        m.stop()

        listen_port = free_port(20000, 30000)
        m = machine("m80", ps2.model_80, {1: ps2.dual_async(8, 4), 2: ps2.modem(5), 3: NIC},
                    ["serial2_device = automation", "serial3_device = loopback", "serial4_device = automation",
                     "mca_serial_1=ibm_dual_async", "mca_serial_2=ibm_modem"],
                    ["[Network]", "net_01_card = 3c529tp", "net_01_net_type = none", "",
                     "[%s]" % MODEM, "listen_port = %d" % listen_port, "listen_addr = 127.0.0.1", "telnet_mode = 0", ""])
        want = {1: (4, FIFO), 4: (3, FIFO), 5: (3, FIFO), 8: (3, FIFO)}

        def placed():
            ports, _ = found(m)
            nic = ask(m, "ior 0x200 2")["values"][0]
            return {k: v[:2] for k, v in ports.items()} == want and ports[4][2:] == (0x55, 0x34) and nic == 0x6D50, \
                "%s, the network card %04x" % (ports, nic)

        start(m)
        report("m80", *placed())

        names = devices(m)
        ask(m, "serial lines 2 1 0 1 0")
        uart = Uart(m, 8)
        time.sleep(0.3)
        msr = [uart.get(6) & 0xF0]
        ask(m, "serial lines 2 0 1 0 1")
        time.sleep(0.3)
        msr.append(uart.get(6) & 0xF0)
        at = ask(m, "serial read 2 0 1")["pos"]
        uart.send(b"to the outside")
        ask(m, "wait serial 3000 2 %d outside" % at)
        out = bytes.fromhex(ask(m, "serial read 2 %d" % at)["data"])
        ask(m, "serial write 2 " + b"back".hex())
        back = uart.read(b"back", 5)
        report("lines", names == {1: "none", 2: "automation", 3: "loopback", 4: "char_modem"}
               and msr == [0x90, 0x60] and out == b"to the outside" and back == b"back",
               [names, ["%02x" % v for v in msr], out, back])

        run_modem(m, 5, listen_port, report)

        ask(m, "memw 0x8000 " + bytes(42).hex())
        ask(m, "reset hard")
        time.sleep(1)
        start(m)
        report("reset", *placed())
        m.stop()
        with open(os.path.join(workdir, "m80", "86box.cfg")) as f:
            cfg = f.read()
        report("config", "mca_serial_1 = ibm_dual_async\n" in cfg and "mca_serial_2 = ibm_modem\n" in cfg,
               [line for line in cfg.splitlines() if "mca_serial" in line])

        m = machine("isa", None, {}, ["serial2_device = loopback", "mca_serial_1 = ibm_dual_async"])
        boot(m, BANNER)
        ports, _ = found(m)
        with open(m.log_path, errors="replace") as f:
            said = "mca_serial_1 is ibm_dual_async, but this machine has no Micro Channel" in f.read()
        report("isa", set(ports) == {1, 2} and set(devices(m)) == {1, 2} and said,
               "%s; %s" % (ports, "the log says so" if said else "nothing in the log"))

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
