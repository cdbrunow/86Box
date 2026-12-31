#!/usr/bin/env python3
"""End-to-end smoke test of `post`, the POST card's codes in `panel`.

A headless machine (vli486sv2g) with the POST card boots postcard_guest.asm
from a floppy, which writes each key typed to port 80h.

    none    held at a hard reset, before the BIOS has run: [null, null]
    first   after the BIOS's first code: [code, null]
    two     two codes written by the guest: the last one, then the one before
    again   the last one written again: no change
    cad     Ctrl+Alt+Del keeps the codes; the BIOS's next ones follow them
    hard    a hard reset clears them
    absent  a machine without the card has no `post`

How to run
----------
    python3 tests/device/postcard_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The build needs automation (-D AUTOMATION=ON); `nasm` must be on PATH. Prints
one PASS/FAIL line per case; exits 0 when all pass, 1 when any fails, 2 when
the harness itself can't run.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from serial_cut_smoke import assemble, boot, write_config  # noqa: E402
from char_modem_dial_smoke import HarnessError, Machine, scancodes  # noqa: E402

BANNER = "POSTCARD READY"


def post(m):
    """The codes, or "absent"."""
    return m.request("panel").get("post", "absent")


def write(m, letter):
    """Have the guest write a letter's code; wait until it has."""
    m.press(scancodes(letter)[1])
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if m.request("memr 0x4f0 1")["data"] == "%02x" % ord(letter):
            return
        time.sleep(0.05)
    raise HarnessError("the guest never wrote %r" % letter)


def first_code(m):
    """Held after a reset, run in small steps until a code is written."""
    for _ in range(5000):
        codes = post(m)
        if codes[0] is not None:
            return codes
        m.request("step 1")
    raise HarnessError("the BIOS never wrote a code")


def run(m, report):
    """The cases of the machine with the card."""
    boot(m, BANNER)
    m.request("hold")
    m.request("reset hard")
    none = post(m)
    first = first_code(m)
    m.request("release")
    report("none", none == [None, None], none)
    report("first", isinstance(first[0], int) and first[1] is None, first)

    time.sleep(1)
    boot(m, BANNER)
    write(m, "a")
    write(m, "b")
    report("two", post(m) == [ord("b"), ord("a")], post(m))
    write(m, "c")
    m.request("memw 0x4f0 00")
    write(m, "c")
    report("again", post(m) == [ord("c"), ord("b")], post(m))

    m.request("hold")
    m.request("reset cad")
    kept = codes = post(m)
    for _ in range(5000):
        codes = post(m)
        if codes != kept:
            break
        m.request("step 1")
    m.request("release")
    report("cad", kept == [ord("c"), ord("b")] and None not in codes and codes != kept, [kept, codes])

    m.request("hold")
    m.request("reset hard")
    codes = post(m)
    report("hard", codes == [None, None], codes)
    m.request("release")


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

    workdir = tempfile.mkdtemp(prefix="postcard-")
    try:
        for card in (1, 0):
            vmdir = os.path.join(workdir, "card%d" % card)
            os.mkdir(vmdir)
            write_config(vmdir, assemble(args.nasm, "postcard_guest.asm", vmdir), [],
                         ["[Other peripherals]", "postcard_enabled = %d" % card])
            m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
            try:
                m.start()
                if card:
                    run(m, report)
                else:
                    boot(m, BANNER)
                    write(m, "a")
                    report("absent", post(m) == "absent", post(m))
            finally:
                m.stop()
        print("%d case(s) failed: %s" % (len(failed), ", ".join(failed)) if failed
              else "all cases passed")
        return 1 if failed else 0
    except (HarnessError, OSError, ValueError, KeyError, subprocess.CalledProcessError) as err:
        print("harness: %s" % err, file=sys.stderr)
        return 2
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
