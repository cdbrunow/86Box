#!/usr/bin/env python3
"""End-to-end smoke test of `text` in graphics modes the BIOS didn't set.

A headless machine (vli486sv2g) boots text_graphics_guest.asm from a floppy,
once with each of several video cards. For each card:

    a  in the BIOS's text mode, `text` gives the screen
    b  mode 13h set by writing the card's registers, the BIOS mode byte still
       3 (as Windows' display drivers leave it): `text` answers `not a text
       mode`, and `wait text` doesn't match what is still at B8000h
    c  mode 3's registers written back: `text` gives the screen, `wait text`
       matches
    d  mode 13h and then mode 3 set through INT 10h: refused, then the screen
    e  a font being loaded in a text mode (graphics controller at A0000h):
       still a text mode
    f  the start address and the cursor moved by the card's registers, the BIOS
       not told, as Linux's console scrolls: `text` and `wait text` give what
       is there, row by row of the BIOS's width whatever the card's row offset
       is, and the cursor where it is; BIOS mode 3 brings the
       guest's screen back

A CGA, which isn't an SVGA card and has no mode 13h, runs a only: its answers
come from the BIOS mode byte alone.

How to run
----------
    python3 tests/video/text_graphics_smoke.py \\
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

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "device", "modem"))
from char_modem_dial_smoke import F1, HarnessError, Machine, scancodes, tail  # noqa: E402

FLOPPY_SIZE = 1474560
BOOT_TIMEOUT = 120.0
BANNER = "TEXTGFX READY"
CARDS = ["et4000w32i_vlb", "s3_trio64_vlb", "cl_gd5428_migrated_vlb", "mach32_vlb", "vga", "cga"]


def build_floppy(nasm, workdir):
    """Assemble the guest and make a 1.44 MB image of it."""
    path = os.path.join(workdir, "guest.bin")
    subprocess.run([nasm, "-f", "bin", "-o", path,
                    os.path.join(HERE, "text_graphics_guest.asm")], check=True)
    with open(path, "rb") as f:
        sector = f.read()
    img = os.path.join(workdir, "guest.img")
    with open(img, "wb") as f:
        f.write(sector + bytes(FLOPPY_SIZE - len(sector)))
    return img


def write_config(vmdir, floppy, card):
    """Write 86box.cfg: vli486sv2g with the video card."""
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
            "gfxcard = " + card,
            "",
            "[Floppy and CD-ROM drives]",
            "fdd_01_type = 35_2hd",
            "fdd_01_fn = " + floppy,
            "fdd_02_type = none",
        ]) + "\n")


def boot(m):
    """Wait for the guest's banner, pressing F1 at the BIOS CMOS stop."""
    deadline = time.monotonic() + BOOT_TIMEOUT
    last_f1 = 0.0
    while time.monotonic() < deadline:
        text = "\n".join(m.screen())
        if BANNER in text:
            return
        if "F1" in text and time.monotonic() - last_f1 > 3:
            m.press(F1)
            last_f1 = time.monotonic()
        time.sleep(0.5)
    raise HarnessError("the guest never started; screen: %s" % tail(m.screen()))


def key(m, letter):
    """Type a letter and wait until the guest has done it."""
    m.press(scancodes(letter)[1])
    want = "%02x" % ord(letter)
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if m.request("memr 0x4f0 1")["data"] == want:
            return
        time.sleep(0.05)
    raise HarnessError("the guest never answered %r" % letter)


def is_text(m):
    """`text` gives the guest's screen."""
    return any(BANNER in row for row in m.screen())


def refused(m, mode):
    """`text` says a graphics mode, with this BIOS mode byte."""
    reply = m.request("text")
    return (not reply["ok"] and reply["error"] == "not a text mode" and reply["mode"] == mode)


def matched(m):
    """Whether `wait text` finds the banner."""
    return m.request("wait text 200 " + BANNER)["matched"]


def run(card, m):
    """Run one card's cases; return the names of those that failed."""
    failed = []

    def report(name, ok):
        print("%s %s %s" % ("PASS" if ok else "FAIL", card, name), flush=True)
        if not ok:
            failed.append("%s %s" % (card, name))

    report("a", is_text(m) and matched(m))
    if card == "cga":
        return failed
    key(m, "g")
    report("b", refused(m, 3) and not matched(m))
    key(m, "t")
    report("c", is_text(m) and matched(m))
    key(m, "b")
    ok = refused(m, 0x13)
    key(m, "c")
    report("d", ok and is_text(m))
    key(m, "f")
    ok = m.request("text")["ok"]
    key(m, "t")
    report("e", ok and is_text(m))
    key(m, "c")
    cursor = m.request("text")["cursor"]
    key(m, "s")
    reply = m.request("text")
    row = bytes.fromhex(reply["chars"][1])[:8]
    ok = (row == b"SCROLLED" and reply["attrs"][1].startswith("1e" * 8) and reply["cursor"] == [1, 0]
          and not is_text(m) and not matched(m) and m.request("wait text 200 SCROLLED")["matched"])
    key(m, "c")
    report("f", ok and cursor == [0, len(BANNER)] and is_text(m))
    return failed


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--86box", dest="exe", required=True)
    parser.add_argument("--rompath")
    parser.add_argument("--nasm", default="nasm")
    args = parser.parse_args()

    if not shutil.which(args.nasm):
        print("%s isn't installed" % args.nasm, file=sys.stderr)
        return 2

    workdir = tempfile.mkdtemp(prefix="textgfx-")
    failed = []
    try:
        for card in CARDS:
            vmdir = os.path.join(workdir, card)
            os.mkdir(vmdir)
            write_config(vmdir, build_floppy(args.nasm, vmdir), card)
            m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
            try:
                m.start()
                boot(m)
                failed += run(card, m)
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
