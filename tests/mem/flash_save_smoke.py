#!/usr/bin/env python3
"""End-to-end smoke test that a flash BIOS chip's file is saved while the
machine runs, so that a process killed instead of closed loses nothing.

    kept      an IBM PC 350 (pc330_65x6), whose BIOS keeps the list of what is
              plugged in in its flash chip, has its CMOS set up. At the first
              start it opens its set-up, to say that the list is new. Killed
              there and started again, it doesn't: it goes to 1962, IBM's code
              for a disk with nothing to start. And so once more
    same      the file is what a clean end leaves, byte for byte
    intel     a byte programmed into that chip is in the file 2 s of emulated
              time later and not before, in a new file put in the old one's
              place, with nothing left beside it
    sst       the same with the SST chip of an HP Vectra VL 5 (vectra54)
    untouched a chip that nobody writes has no file while the machine runs

How to run
----------
    python3 tests/mem/flash_save_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The build needs automation (-D AUTOMATION=ON). Prints one PASS/FAIL line per
case; exits 0 when all pass, 1 when any fails, 2 when the harness itself can't
run.
"""

import argparse
import os
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "device", "modem"))
from char_modem_dial_smoke import HarnessError, Machine, tail  # noqa: E402

# The CMOS of a pc330_65x6 with this CPU, 8 MB, a 1.44 MB drive and a disk, once
# its set-up was saved; zeros follow.
CMOS = bytes.fromhex(
    "070013001400042912262602508000004099109c0f8002001c0024ffff00083900010000000000009000000000000526"
    "001c208a700000000000000000000000000000000000000000000100000f000400000000000000000000000000000000"
    "0792000100010000090e0010000008000000000000004200f01439000000025d55556a55565910c40000000000000000"
    "5a5555555555555555555555555555555555555555555555555555555555555555555555555555555555555555555555"
    "55555555aaaa55555515").ljust(256, b"\0")

PC330 = """[Machine]
machine = pc330_65x6
cpu_family = pentium_p54c
cpu_speed = 75000000
cpu_multi = 1.5
fpu_type = internal
mem_size = 8192
time_sync = local

[Hard disks]
hdd_01_parameters = 63, 16, 1024, 0, ide
hdd_01_ide_channel = 0:0
hdd_01_fn = hd.img

[Floppy and CD-ROM drives]
fdd_01_type = 35_2hd
fdd_02_type = none
"""
VECTRA = PC330.replace("pc330_65x6", "vectra54").split("[Hard disks]")[0]


def ask(m, line):
    reply = m.request(line)
    if not reply.get("ok"):
        raise HarnessError("%s: %s" % (line, reply.get("error")))
    return reply


def start(args, vmdir):
    m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
    m.start()
    return m


def kill(m):
    """SIGKILL, as a power switch does to an AT PC's process."""
    m.proc.kill()
    m.proc.wait()
    m.sock.close()
    m.sock = None
    if os.path.exists(m.sock_path):
        os.remove(m.sock_path)


def until(m, *texts):
    """Which of these the screen shows first."""
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        screen = "\n".join(m.screen())
        for text in texts:
            if text in screen:
                return text
        time.sleep(0.5)
    raise HarnessError("none of %s; screen: %s" % (texts, tail(m.screen())))


def read(path):
    if not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        return f.read()


def program(m, name, vmdir, writes, report):
    """Bus writes that program 5Ah over a byte, and when that is in the file."""
    path = os.path.join(vmdir, "nvr", name + ".bin")
    ask(m, "hold")
    ask(m, "step 2500")  # whatever the BIOS wrote is saved
    old = read(path)
    inode = os.stat(path).st_ino if old else None
    for address, value in writes:
        ask(m, "memw 0x%x %02x" % (address, value))
    ask(m, "step 1900")
    early = read(path) != old
    ask(m, "step 200")
    new = read(path)
    changed = [i for i, (a, b) in enumerate(zip(old or b"", new or b"")) if a != b]
    good = new is not None and (old is None or (len(new) == len(old) and len(changed) == 1
                                                and new[changed[0]] == 0x5A and os.stat(path).st_ino != inode))
    left = [f for f in os.listdir(os.path.join(vmdir, "nvr")) if f.endswith(".part")]
    report(not early and good and 0x5A in (new or b"") and not left,
           "%s; early: %s; bytes changed: %d; left beside it: %s"
           % ("%d bytes" % len(new) if new else "no file", early, len(changed), left or "nothing"))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--86box", dest="exe", required=True)
    parser.add_argument("--rompath")
    args = parser.parse_args()

    failed = []

    def report(name, ok, got):
        print("%s %s: %s" % ("PASS" if ok else "FAIL", name, got), flush=True)
        if not ok:
            failed.append(name)

    workdir = tempfile.mkdtemp(prefix="flashsave-")
    m = None
    try:
        vmdir = os.path.join(workdir, "pc330")
        os.makedirs(os.path.join(vmdir, "nvr"))
        with open(os.path.join(vmdir, "86box.cfg"), "w") as f:
            f.write(PC330)
        with open(os.path.join(vmdir, "nvr", "pc330_65x6.nvr"), "wb") as f:
            f.write(CMOS)
        saved = os.path.join(vmdir, "nvr", "pc330_65x6.bin")

        got = []
        for _ in range(3):
            m = start(args, vmdir)
            got.append(until(m, "Configuration/Setup Utility", "1962"))
            time.sleep(4)
            kill(m)
        report("kept", got == ["Configuration/Setup Utility", "1962", "1962"], got)

        killed = read(saved)
        m = start(args, vmdir)
        until(m, "Configuration/Setup Utility", "1962")
        m.stop()
        closed = read(saved)
        report("same", killed is not None and killed == closed,
               "%s bytes after the kill, %s after a clean end" % tuple(len(d) if d else 0 for d in (killed, closed)))

        m = start(args, vmdir)
        until(m, "Configuration/Setup Utility", "1962")
        # The first data block, which the BIOS leaves alone; A16 is inverted.
        program(m, "pc330_65x6", vmdir, ((0xFFFE8010, 0x40), (0xFFFE8010, 0x5A), (0xFFFE8010, 0xFF)),
                lambda ok, text: report("intel", ok, text))
        kill(m)

        vmdir = os.path.join(workdir, "vectra")
        os.mkdir(vmdir)
        with open(os.path.join(vmdir, "86box.cfg"), "w") as f:
            f.write(VECTRA)
        m = start(args, vmdir)
        ask(m, "hold")
        ask(m, "step 5000")
        there = os.listdir(os.path.join(vmdir, "nvr"))
        report("untouched", "vectra54.bin" not in there, there)
        ask(m, "release")
        time.sleep(5)
        base = 0xFFFE0000
        unlock = ((base + 0x5555, 0xAA), (base + 0x2AAA, 0x55), (base + 0x5555, 0xA0))
        got = []
        for byte in (0x0010, 0x0011):  # the first makes the file, the second replaces it
            program(m, "vectra54", vmdir, (*unlock, (base + byte, 0x5A)), lambda *how: got.append(how))
        report("sst", all(ok for ok, _ in got), " / ".join(text for _, text in got))
        kill(m)
        m = None

        print("%d case(s) failed: %s" % (len(failed), ", ".join(failed)) if failed else "all cases passed")
        return 1 if failed else 0
    except (HarnessError, OSError, ValueError, KeyError) as err:
        print("harness: %s" % err, file=sys.stderr)
        return 2
    finally:
        if m is not None and m.sock is not None:
            m.stop()
        shutil.rmtree(workdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
