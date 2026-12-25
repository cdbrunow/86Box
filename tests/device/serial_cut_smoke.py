#!/usr/bin/env python3
"""End-to-end smoke test of automation's `serial cut`.

A headless machine (vli486sv2g) boots serial_cut_guest.asm from a floppy, which
sends and receives on COM1 (a loopback plug) and COM2 (the automation backend)
all the time. COM2 shows both ends of each wire: `serial read`, `serial write`
and `serial lines` are the backend's end, the guest's memory the other.

    a       with nothing cut, bytes pass both ways, and every line
    td, rd  that wire cut on COM2: its bytes are lost, also after it is
            joined again; the other way they still pass; `panel` counts a
            byte lost on TD and not one lost on RD
    rts, dtr, cts, dsr, dcd, ri
            that wire cut on COM2: its line is off at the far end, the others
            stay on, and it comes back when it is joined
    plug    COM1's plug: with TD, or RD, cut nothing comes back; with RTS cut
            CTS goes off, with DTR cut DSR, DCD and RI
    reset   the mask outlives `reset hard`
    errors  a port that isn't there or isn't enabled, and a bad mask, are
            refused and change nothing
    modem   (another machine, with the modem on COM1) with TD cut `AT` gets no
            answer; a call ends when DTR is cut

How to run
----------
    python3 tests/device/serial_cut_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The build needs automation (-D AUTOMATION=ON); `nasm` must be on PATH. Prints
one PASS/FAIL line per case; exits 0 when all pass, 1 when any fails, 2 when
the harness itself can't run.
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
sys.path.insert(0, os.path.join(HERE, "modem"))
import char_modem_dial_smoke as dial  # noqa: E402
from char_modem_dial_smoke import F1, HarnessError, Listener, Machine, Terminal, tail  # noqa: E402

FLOPPY_SIZE = 1474560
BOOT_TIMEOUT = 120.0
BANNER = "SERCUT READY"
SETTLE = 0.3  # seconds for the guest to have seen a change

TD, RD, RTS, CTS, DTR, DSR, DCD, RI = (1 << n for n in range(8))
MSR = {"cts": 0x10, "dsr": 0x20, "ri": 0x40, "dcd": 0x80}
ALL = 0xF0


def assemble(nasm, source, workdir):
    """Assemble a boot sector and make a 1.44 MB image of it."""
    path = os.path.join(workdir, "guest.bin")
    subprocess.run([nasm, "-f", "bin", "-o", path, os.path.join(HERE, source)], check=True)
    with open(path, "rb") as f:
        sector = f.read()
    img = os.path.join(workdir, "guest.img")
    with open(img, "wb") as f:
        f.write(sector + bytes(FLOPPY_SIZE - len(sector)))
    return img


def write_config(vmdir, floppy, ports, extra=()):
    """Write 86box.cfg: vli486sv2g with these lines in its ports' section."""
    with open(os.path.join(vmdir, "86box.cfg"), "w") as f:
        f.write("\n".join([
            "[Machine]",
            "machine = vli486sv2g",
            "cpu_family = i486dx2",
            "cpu_speed = 66666666",
            "cpu_multi = 2",
            "fpu_type = internal",
            "mem_size = 4096",
            "",
            "[Video]",
            "gfxcard = et4000w32i_vlb",
            "",
            "[Floppy and CD-ROM drives]",
            "fdd_01_type = 35_2hd",
            "fdd_01_fn = " + floppy,
            "fdd_02_type = none",
            "",
            "[Ports (COM & LPT)]",
            *ports,
            "",
            *extra,
        ]) + "\n")


def boot(m, banner):
    """Wait for the guest's banner, pressing F1 at the BIOS CMOS stop."""
    deadline = time.monotonic() + BOOT_TIMEOUT
    last_f1 = 0.0
    while time.monotonic() < deadline:
        text = "\n".join(m.screen())
        if banner in text:
            return
        if "F1" in text and time.monotonic() - last_f1 > 3:
            m.press(F1)
            last_f1 = time.monotonic()
        time.sleep(0.5)
    raise HarnessError("the guest never started; screen: %s" % tail(m.screen()))


def guest(m, port):
    """What the guest has of a port: sent, received, last byte, lines."""
    data = bytes.fromhex(m.request("memr 0x%x 8" % (0x8000 + 8 * (port - 1)))["data"])
    return struct.unpack("<HHBB", data[:6])


def panel(m, port):
    """The port's entry in `panel`."""
    return next(p for p in m.request("panel")["serial"] if p["port"] == port)


def cut(m, port, mask):
    """Cut wires and give the guest time to see it."""
    reply = m.request("serial cut %d %d" % (port, mask))
    if reply != {"ok": True, "port": port, "mask": mask}:
        raise HarnessError("serial cut %d %d: %s" % (port, mask, reply))
    time.sleep(SETTLE)


def to_guest(m, data):
    """Send bytes from COM2's backend; how many the guest got, and if all were taken."""
    before = guest(m, 2)[1]
    taken = m.request("serial read 2 0 1")["taken"]
    m.request("serial write 2 " + data.hex())
    time.sleep(SETTLE)
    return guest(m, 2)[1] - before, m.request("serial read 2 0 1")["taken"] - taken


def from_guest(m):
    """How many bytes the guest sent on COM2 in a while, and how many arrived."""
    sent, pos = guest(m, 2)[0], m.request("serial read 2 0 1")["pos"]
    time.sleep(SETTLE)
    pos = m.request("serial read 2 0 1")["pos"] - pos
    return (guest(m, 2)[0] - sent) & 0xFFFF, pos


def lines(m):
    """COM2's lines at their far ends: rts and dtr at the backend, the rest at the guest."""
    reply = m.request("serial read 2 0 1")
    on = {n for n in ("rts", "dtr") if reply[n]}
    msr = guest(m, 2)[3]
    return on | {n for n, bit in MSR.items() if msr & bit}


def run_wires(m, report):
    """The cases on the guest that sends and receives all the time."""
    every = {"rts", "dtr", "cts", "dsr", "dcd", "ri"}
    m.request("serial lines 2 1 1 1 1")
    time.sleep(SETTLE)

    sent, arrived = from_guest(m)
    report("a", sent > 50 and arrived > 50 and to_guest(m, b"abcd") == (4, 4) and lines(m) == every)

    cut(m, 2, TD)
    before = panel(m, 2)["tx_bytes"]
    sent, arrived = from_guest(m)
    ok = sent > 50 and arrived == 0 and panel(m, 2)["tx_bytes"] - before > 50
    ok = ok and to_guest(m, b"abcd") == (4, 4) and lines(m) == every
    cut(m, 2, 0)
    report("td", ok and from_guest(m)[1] > 50)

    cut(m, 2, RD)
    before = panel(m, 2)["rx_bytes"]
    ok = to_guest(m, b"abcd") == (0, 4) and panel(m, 2)["rx_bytes"] == before
    ok = ok and from_guest(m)[1] > 50 and lines(m) == every
    count = guest(m, 2)[1]
    cut(m, 2, 0)
    ok = ok and guest(m, 2)[1] == count
    report("rd", ok and to_guest(m, b"xyz") == (3, 3) and guest(m, 2)[2] == ord("z"))

    for name, bit in (("rts", RTS), ("dtr", DTR), ("cts", CTS), ("dsr", DSR), ("dcd", DCD), ("ri", RI)):
        cut(m, 2, bit)
        ok = lines(m) == every - {name}
        if name in ("rts", "dtr"):
            ok = ok and panel(m, 2)[name]  # still as the guest sets it
        cut(m, 2, 0)
        report(name, ok and lines(m) == every)

    ok = guest(m, 1)[3] == ALL
    for mask, msr in ((RTS, ALL & ~MSR["cts"]), (DTR, MSR["cts"]), (0, ALL)):
        cut(m, 1, mask)
        ok = ok and guest(m, 1)[3] == msr
    for mask in (TD, RD):
        cut(m, 1, mask)
        was = guest(m, 1)[1]
        time.sleep(SETTLE)
        ok = ok and guest(m, 1)[1] == was
        cut(m, 1, 0)
        was = guest(m, 1)[1]
        time.sleep(SETTLE)
        ok = ok and guest(m, 1)[1] - was > 50
    report("plug", ok)

    m.request("hold")
    reply = m.request("serial cut 2 %d" % (TD | DCD))
    m.request("release")
    m.request("reset hard")
    time.sleep(2)
    boot(m, BANNER)
    time.sleep(1)
    ok = reply["ok"] and from_guest(m)[1] == 0 and lines(m) == every - {"dcd"}
    cut(m, 2, 0)
    report("reset", ok and from_guest(m)[1] > 50 and lines(m) == every)

    ok = True
    for args, error in (("3 1", "no such port"), ("0 1", "no such port"), ("9 1", "no such port"),
                        ("x 1", "no such port"), ("2 256", "bad mask"), ("2 -1", "bad mask"),
                        ("2 z", "bad mask")):
        reply = m.request("serial cut " + args)
        ok = ok and not reply["ok"] and reply["error"] == error
    time.sleep(SETTLE)
    report("errors", ok and from_guest(m)[1] > 50 and lines(m) == every)


def run_modem(m, gateway, report):
    """The modem's machine: no answer with TD cut, a call lost with DTR cut."""
    term = Terminal(m, lambda s: None)
    term.boot()
    term.reset()
    cut(m, 1, TD)
    term.command("AT")
    ok = not term.wait_ok(3)
    cut(m, 1, 0)
    term.command("AT")
    ok = ok and term.wait_ok()
    term.command("ATDT127.0.0.1:%d" % gateway.port)
    got, _, _ = term.wait_for(["CONNECT", "NO CARRIER", "BUSY", "ERROR"], dial.CONNECT_TIMEOUT)
    seen, _, _ = term.wait_for(["HELLO-CUT"], 10)
    ok = ok and got == "CONNECT" and bool(seen) and m.dcd()
    closed = gateway.closed_count()
    cut(m, 1, DTR)
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and (m.dcd() or gateway.closed_count() == closed):
        time.sleep(0.25)
    report("modem", ok and not m.dcd() and gateway.closed_count() == closed + 1)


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

    def report(name, ok):
        print("%s %s" % ("PASS" if ok else "FAIL", name), flush=True)
        if not ok:
            failed.append(name)

    workdir = tempfile.mkdtemp(prefix="sercut-")
    gateway = Listener("gateway", b"HELLO-CUT\r\n")
    try:
        for name in ("wires", "modem"):
            vmdir = os.path.join(workdir, name)
            os.mkdir(vmdir)
            if name == "wires":
                write_config(vmdir, assemble(args.nasm, "serial_cut_guest.asm", vmdir),
                             ["serial1_device = loopback", "serial2_device = automation"])
            else:
                dial.write_config(vmdir, dial.build_floppy(args.nasm, vmdir), [("telnet_mode", 0)])
            m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
            try:
                m.start()
                if name == "wires":
                    boot(m, BANNER)
                    run_wires(m, report)
                else:
                    run_modem(m, gateway, report)
            finally:
                m.stop()
        print("%d case(s) failed: %s" % (len(failed), ", ".join(failed)) if failed
              else "all cases passed")
        return 1 if failed else 0
    except (HarnessError, OSError, ValueError, KeyError, subprocess.CalledProcessError) as err:
        print("harness: %s" % err, file=sys.stderr)
        return 2
    finally:
        gateway.close()
        shutil.rmtree(workdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
