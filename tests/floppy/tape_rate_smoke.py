#!/usr/bin/env python3
"""End-to-end smoke test of the floppy tape drive's clocks at 500 kbps and 1 Mbps.

A headless machine (vli486sv2g) with a floppy tape drive on unit 1 boots
tape_rate_guest.asm from a floppy, which reads from the tape and steps the
drive at each rate and times both by the BIOS timer, so in the machine's own
time.

    bytes500, steps500    at 500 kbps: 16 us a byte, 2 ms a step pulse
    bytes1000, steps1000  at 1 Mbps: 8 us a byte, 1 ms a step pulse

The pulses are at the shortest step rate, SPECIFY's 0Fh. The bytes read must
be the tape's.

How to run
----------
    python3 tests/floppy/tape_rate_smoke.py \\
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
sys.path.insert(0, os.path.join(HERE, "..", "device"))
from serial_cut_smoke import assemble, boot, write_config  # noqa: E402
from char_modem_dial_smoke import HarnessError, Machine  # noqa: E402

BANNER = "TAPERATE READY"
TICK = 65536 / 1193182.0  # seconds
DONE, FAILED = 2, 0xFF
SEGMENT = 32768
BURSTS, PULSES, READS = 16, 100, 8  # the guest's

# rate, a step pulse and a byte in microseconds
RATES = ((500, 2000, 16), (1000, 1000, 8))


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

    vmdir = tempfile.mkdtemp(prefix="taperate-")
    try:
        words = [(n * 40503 + 7) & 0xFFFF for n in range(SEGMENT // 2)]
        tape = os.path.join(vmdir, "tape.img")
        with open(tape, "wb") as f:
            f.write(struct.pack("<%dH" % len(words), *words))
        floppy = assemble(args.nasm, os.path.join(HERE, "tape_rate_guest.asm"), vmdir)
        write_config(vmdir, floppy, [],
                     ["[Other removable devices]",
                      "tape_01_parameters = 4, fdc",
                      "tape_01_fdd_unit = 1",
                      "tape_01_image_path = " + tape])
        m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
        try:
            m.start()
            boot(m, BANNER)
            deadline = time.monotonic() + 120
            state = 0
            while state not in (DONE, FAILED):
                if time.monotonic() > deadline:
                    raise HarnessError("the guest never finished; results: %s" % data.hex())
                time.sleep(0.5)
                data = bytes.fromhex(m.request("memr 0x600 24")["data"])
                state, where = data[0], data[1]
        finally:
            m.stop()

        if state == FAILED and where == 0:
            raise HarnessError("the drive never answered at 500 kbps")
        ticks = struct.unpack("<4I", data[4:20])
        sums = struct.unpack("<2H", data[20:24])
        for n, (rate, step, byte) in enumerate(RATES):
            for name, took, count, due in (
                    ("bytes", ticks[2 * n], READS * SEGMENT, byte),
                    ("steps", ticks[2 * n + 1], BURSTS * PULSES, step)):
                if not took:
                    report("%s%d" % (name, rate), False, "timed out, want %d us each" % due)
                    continue
                got = took * TICK * 1e6 / count
                # One tick is lost at most, and a tenth is the guest's own time.
                ok = (due - 1.5 * TICK * 1e6 / count) <= got <= due * 1.1
                text = "%.4g us each, want %d" % (got, due)
                if name == "bytes":
                    right = sums[n] == sum(words) & 0xFFFF
                    ok = ok and right
                    text += "; data " + ("right" if right else "wrong")
                report("%s%d" % (name, rate), ok, text)
        print("%d case(s) failed: %s" % (len(failed), ", ".join(failed)) if failed
              else "all cases passed")
        return 1 if failed else 0
    except (HarnessError, OSError, ValueError, KeyError, subprocess.CalledProcessError) as err:
        print("harness: %s" % err, file=sys.stderr)
        return 2
    finally:
        shutil.rmtree(vmdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
