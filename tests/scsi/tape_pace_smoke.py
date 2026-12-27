#!/usr/bin/env python3
"""End-to-end smoke test of a SCSI or ATAPI tape drive's data rate.

A headless machine (vli486sv2g) boots tape_pace_guest.asm from a floppy, which
writes 32 KB records to a blank tape, rewinds, reads them back, compares them
and times both by the BIOS timer, so in the machine's own time.

    python     the Archive Python 04687 (DDS-2) on an AHA-1542CF: 400 KB/s
    viper      the Archive Viper 150 on it: 112.5 KB/s
    buslogic   the Python on a BusLogic BT-445S: the same 400 KB/s
    atapi      the Python on the first IDE channel: the same 400 KB/s
    unpaced    86Box's own drive, which has no data rate: as fast as the card
               moves the data, several times the Python's speed

In each, the write and the read must take the drive's time, never less and at
most a tenth more (the tenth is the guest's and the card's own time), the data
must come back right and the tape's image must hold all of it.

How to run
----------
    python3 tests/scsi/tape_pace_smoke.py \\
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

BANNER = "TAPEPACE READY"
RECORD = 32768
TICK = 65536 / 1193182.0  # seconds
DONE, FAILED = 2, 0xFF
BUS = {"aha154xcf": 0, None: 1, "bt445s": 2}  # the guest's `bus`

# name, drive type, bus, card, data rate in bytes per second, records
CASES = (
    ("python", 3, "scsi", "aha154xcf", 400000, 64),
    ("viper", 1, "scsi", "aha154xcf", 112500, 32),
    ("buslogic", 3, "scsi", "bt445s", 400000, 64),
    ("atapi", 3, "atapi", None, 400000, 64),
    ("unpaced", 0, "scsi", "aha154xcf", 0, 64),
)
UNPACED_AT_LEAST = 1000000  # bytes per second


def config(kind, bus, card, tape):
    """The sections of 86box.cfg for a drive and its card."""
    lines = ["[Storage controllers]", "scsicard_1 = " + card if card else "hdc_1 = ide_isa", ""]
    lines += ["[Other removable devices]", "tape_01_parameters = %d, %s" % (kind, bus)]
    if bus == "scsi":
        lines += ["tape_01_scsi_location = 0:04"]
    else:
        lines += ["tape_01_ide_channel = 0:0"]
    lines += ["tape_01_image_path = " + tape, ""]
    if card == "aha154xcf":
        lines += ["[Adaptec AHA-154xCF #1]", "base = 0330", "bios_addr = 00000", ""]
    elif card:
        lines += ["[BusLogic BT-445S VLB #1]", "base = 0330", "bios_addr = 00000", ""]
    return lines


def wait(m, limit):
    """The guest's results, once it is done."""
    deadline = time.monotonic() + limit
    while time.monotonic() < deadline:
        data = bytes.fromhex(m.request("memr 0x600 12")["data"])
        state, status, wrong, write, read = struct.unpack("<BBHII", data)
        if state == FAILED:
            raise HarnessError("a command failed, status 0x%02x" % status)
        if state == DONE:
            return wrong, write * TICK, read * TICK
        time.sleep(0.5)
    raise HarnessError("the guest never finished; results: %s" % data.hex())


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
    workdir = tempfile.mkdtemp(prefix="tapepace-")
    try:
        for name, kind, bus, card, rate, records in CASES:
            vmdir = os.path.join(workdir, name)
            os.mkdir(vmdir)
            tape = os.path.join(vmdir, "tape.tap")
            with open(tape, "wb") as f:
                f.write(b"\xff" * 4)
            floppy = assemble(args.nasm, os.path.join(HERE, "tape_pace_guest.asm"), vmdir)
            with open(floppy, "r+b") as f:
                f.seek(4)
                f.write(struct.pack("<BBH", BUS[card], 0, records))
            write_config(vmdir, floppy, [], config(kind, bus, card, tape))
            m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
            try:
                m.start()
                boot(m, BANNER)
                wrong, write, read = wait(m, 300)
            finally:
                m.stop()

            size = records * RECORD
            if rate:
                due = size / rate
                # A tick is lost at the end, as the guest starts at one.
                paced = all(due - 2 * TICK <= t <= due * 1.1 + TICK for t in (write, read))
                want = "%.2f s each" % due
            else:
                paced = all(size / max(t, TICK) >= UNPACED_AT_LEAST for t in (write, read))
                want = "under %.2f s each" % (size / UNPACED_AT_LEAST)
            # Every record with its two lengths, the filemark, the end of data.
            whole = os.path.getsize(tape) == records * (RECORD + 8) + 8
            ok = paced and whole and wrong == 0
            print("%s %s: %d KB written in %.2f s, read in %.2f s (want %s); "
                  "%d record(s) wrong, image %s"
                  % ("PASS" if ok else "FAIL", name, size // 1024, write, read, want,
                     wrong, "whole" if whole else "short"), flush=True)
            if not ok:
                failed.append(name)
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
