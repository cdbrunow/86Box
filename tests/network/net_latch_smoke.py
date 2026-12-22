#!/usr/bin/env python3
"""End-to-end smoke test of `panel`'s network `read` and `write`.

Two headless machines (vli486sv2g, an NE2000 each) boot net_latch_guest.asm
from a floppy, plugged into one `vde_switch`. A key typed into a machine
makes it send one broadcast frame. `panel` is polled every 50 ms.

    a  every frame sent by A shows as a `read` on B, also those that arrive
       while B's status bar light is still lit (150 ms)
    b  every frame sent by A shows as a `write` on A
    c  a frame that reaches B just after B has sent one (its light lit by
       the sending) shows as a `read`
    d  with nothing sent, neither machine shows `read` or `write`
    e  with B's cable pulled (`net connect 0 off`), a frame from A shows
       nothing on B; plugged in again, the next one does

How to run
----------
    python3 tests/network/net_latch_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The build needs automation (-D AUTOMATION=ON) and VDE (libvdeplug-dev);
`nasm` and `vde_switch` (package vde2) must be on PATH. Prints one PASS/FAIL
line per case; exits 0 when all pass, 1 when any fails, 2 when the harness
itself can't run.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "device", "modem"))
from char_modem_dial_smoke import F1, HarnessError, Machine, scancodes, tail  # noqa: E402

FLOPPY_SIZE = 1474560
BOOT_TIMEOUT = 120.0
POLL = 0.05            # the server's own polling, twice over
ARRIVE_TIMEOUT = 1.0   # a frame sent shows within this
FRAMES = 30


def build_floppy(nasm, workdir):
    """Assemble the guest and make a 1.44 MB image of it."""
    path = os.path.join(workdir, "guest.bin")
    subprocess.run([nasm, "-f", "bin", "-o", path,
                    os.path.join(HERE, "net_latch_guest.asm")], check=True)
    with open(path, "rb") as f:
        sector = f.read()
    img = os.path.join(workdir, "guest.img")
    with open(img, "wb") as f:
        f.write(sector + bytes(FLOPPY_SIZE - len(sector)))
    return img


def write_config(vmdir, floppy, switch, mac):
    """Write 86box.cfg: vli486sv2g, an NE2000 at 300h on the switch."""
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
            "[Network]",
            "net_01_card = ne2k",
            "net_01_net_type = vde",
            "net_01_host_device = " + switch,
            "",
            "[NE2000 Compatible #1]",
            "base = 0300",
            "irq = 10",
            "mac = " + mac,
        ]) + "\n")


class Guest:
    """One machine running net_latch_guest.asm."""

    def __init__(self, name, machine):
        self.name = name
        self.m = machine

    def boot(self):
        """Wait for the guest's banner, pressing F1 at the BIOS CMOS stop."""
        deadline = time.monotonic() + BOOT_TIMEOUT
        last_f1 = 0.0
        while time.monotonic() < deadline:
            text = "\n".join(self.m.screen())
            if "NETLATCH READY" in text:
                break
            if "F1" in text and time.monotonic() - last_f1 > 3:
                self.m.press(F1)
                last_f1 = time.monotonic()
            time.sleep(0.5)
        else:
            raise HarnessError("%s never started; screen: %s" % (self.name, tail(self.m.screen())))
        info = self.m.request("info")
        if not info["network"][0]["connected"]:
            raise HarnessError("%s's card isn't on the switch: does this build have VDE?" % self.name)

    def send(self):
        """Make the guest send one frame."""
        self.m.press(scancodes("s")[1])

    def light(self):
        """The card's (read, write) since the last call."""
        for ind in self.m.request("panel")["ind"]:
            if ind["kind"] == "network":
                return ind["read"], ind["write"]
        raise HarnessError("no network card in panel")

    def wait_light(self, which, timeout=ARRIVE_TIMEOUT):
        """Poll until `read` (0) or `write` (1) shows; whether it did."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.light()[which]:
                return True
            time.sleep(POLL)
        return False


def run(a, b):
    """Run the cases; return the names of those that failed."""
    failed = []

    def report(name, ok, detail):
        print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail), flush=True)
        if not ok:
            failed.append(name)

    def quiet():
        time.sleep(0.5)
        a.light()
        b.light()

    quiet()
    reads = writes = 0
    for _ in range(FRAMES):
        a.send()
        reads += b.wait_light(0)
        writes += a.wait_light(1)
    report("a", reads == FRAMES, "%d of %d frames showed as read on B" % (reads, FRAMES))
    report("b", writes == FRAMES, "%d of %d frames showed as write on A" % (writes, FRAMES))

    seen = 0
    for _ in range(10):
        quiet()
        b.send()
        sent = b.wait_light(1)
        a.send()
        seen += sent and b.wait_light(0)
    report("c", seen == 10, "%d of 10 frames right after B's own showed as read" % seen)

    quiet()
    lights = []
    for _ in range(20):
        lights += [a.light(), b.light()]
        time.sleep(POLL)
    report("d", not any(any(x) for x in lights), "nothing sent, nothing shown")

    b.m.request("net connect 0 off")
    quiet()
    a.send()
    dark = not b.wait_light(0)
    b.m.request("net connect 0 on")
    quiet()
    a.send()
    back = b.wait_light(0)
    report("e", dark and back, "unplugged: %s; plugged in again: %s"
           % ("nothing" if dark else "a read", "a read" if back else "nothing"))
    return failed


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

    workdir = tempfile.mkdtemp(prefix="netlatch-")
    switch = os.path.join(workdir, "sw")
    machines = []
    vde = None
    try:
        vde = subprocess.Popen(["vde_switch", "-s", switch], stdin=subprocess.PIPE,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        deadline = time.monotonic() + 10
        while not os.path.exists(os.path.join(switch, "ctl")):
            if vde.poll() is not None or time.monotonic() > deadline:
                raise HarnessError("vde_switch didn't start")
            time.sleep(0.1)
        guests = []
        for i, name in enumerate("AB"):
            vmdir = os.path.join(workdir, name)
            os.mkdir(vmdir)
            floppy = build_floppy(args.nasm, vmdir)
            write_config(vmdir, floppy, switch, "00:00:0%d" % (i + 1))
            m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
            machines.append(m)
            m.start()
            guests.append(Guest(name, m))
        for g in guests:
            g.boot()
        failed = run(*guests)
        print("%d case(s) failed: %s" % (len(failed), ", ".join(failed)) if failed
              else "all 5 case(s) passed")
        return 1 if failed else 0
    except (HarnessError, OSError, ValueError, subprocess.CalledProcessError) as err:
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
