#!/usr/bin/env python3
"""End-to-end smoke test of a video card in a board with video of its own.

A headless pb450, whose BIOS has the video BIOS of the board's Cirrus Logic chip
in it, starts once with the board's own video and once with each of two ISA
cards. For each:

    bios     the video BIOS at C0000h is the one that belongs to it
    picture  the BIOS's text is seen: the frame isn't black, nor nearly

How to run
----------
    python3 tests/video/onboard_video_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The build needs automation (-D AUTOMATION=ON). Prints one PASS/FAIL line per
case; exits 0 when all pass, 1 when any fails, 2 when the harness itself can't
run.
"""

import argparse
import os
import shutil
import struct
import sys
import tempfile
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "device", "modem"))
from char_modem_dial_smoke import HarnessError, Machine, tail  # noqa: E402

BOOT_TIMEOUT = 120.0
BANNER = "PhoenixBIOS Version 4.03"
CARDS = {"internal": b"Cirrus Logic", "tvga8900": b"TRIDENT MICROSYSTEMS", "et4000ax": b"Tseng Laboratories"}
LEAST_LIT = 3000  # pixels of the BIOS's first lines


def write_config(vmdir, card):
    with open(os.path.join(vmdir, "86box.cfg"), "w") as f:
        f.write("\n".join([
            "[Machine]", "machine = pb450", "cpu_family = i486dx2", "cpu_speed = 66666666", "cpu_multi = 2",
            "fpu_type = internal", "mem_size = 8192", "",
            "[Video]", "gfxcard = " + card, "",
            "[Floppy and CD-ROM drives]", "fdd_01_type = 35_2hd", "fdd_02_type = none"]) + "\n")


def lit(path):
    """How many pixels of an 8-bit PNG with no interlace aren't black."""
    with open(path, "rb") as f:
        png = f.read()
    at, data = 8, b""
    while at < len(png):
        size, kind = struct.unpack(">I4s", png[at:at + 8])
        body = png[at + 8:at + 8 + size]
        if kind == b"IHDR":
            width, height, depth, colour = struct.unpack(">IIBB", body[:10])
        elif kind == b"IDAT":
            data += body
        at += size + 12
    if depth != 8 or colour not in (2, 6):
        raise HarnessError("a PNG of depth %d, colour type %d" % (depth, colour))
    bpp = 3 if colour == 2 else 4
    raw, stride = zlib.decompress(data), width * bpp
    above, count = bytearray(stride), 0
    for y in range(height):
        start = y * (stride + 1)
        line, how = bytearray(raw[start + 1:start + 1 + stride]), raw[start]
        for i in range(stride):
            left = line[i - bpp] if i >= bpp else 0
            corner = above[i - bpp] if i >= bpp else 0
            up = above[i]
            guess = left + up - corner
            paeth = min((left, up, corner), key=lambda v: abs(guess - v))
            line[i] = (line[i] + (0, left, up, (left + up) // 2, paeth)[how]) & 0xFF
        count += sum(1 for x in range(0, stride, bpp) if any(line[x:x + 3]))
        above = line
    return count


def run(m, vmdir, card, report):
    deadline = time.monotonic() + BOOT_TIMEOUT
    while not any(BANNER in row for row in m.screen()):
        if time.monotonic() > deadline:
            raise HarnessError("the BIOS never started; screen: %s" % tail(m.screen()))
        time.sleep(0.5)
    time.sleep(2)
    rom = bytes.fromhex(m.request("memr 0xc0000 32768")["data"])
    report("bios", rom.startswith(b"\x55\xaa") and [c for c, name in CARDS.items() if name in rom] == [card])
    shot = os.path.join(vmdir, "shot.png")
    reply = m.request("screenshot " + shot)
    got = lit(shot) if reply["ok"] else -1
    report("picture (%d pixels lit)" % got, got > LEAST_LIT)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--86box", dest="exe", required=True)
    parser.add_argument("--rompath")
    args = parser.parse_args()

    workdir = tempfile.mkdtemp(prefix="onboard-")
    failed = []
    try:
        for card in CARDS:
            def report(name, ok):
                print("%s %s %s" % ("PASS" if ok else "FAIL", card, name), flush=True)
                if not ok:
                    failed.append("%s %s" % (card, name))

            vmdir = os.path.join(workdir, card)
            os.mkdir(vmdir)
            write_config(vmdir, card)
            m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
            try:
                m.start()
                run(m, vmdir, card, report)
            finally:
                m.stop()
        print("%d case(s) failed: %s" % (len(failed), ", ".join(failed)) if failed else "all cases passed")
        return 1 if failed else 0
    except (HarnessError, OSError, ValueError, KeyError) as err:
        print("harness: %s" % err, file=sys.stderr)
        return 2
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
