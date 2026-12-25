#!/usr/bin/env python3
"""End-to-end smoke test of the `serialN_addr` and `serialN_irq` keys.

A headless machine boots serial_settings_guest.asm from a floppy, once for each
case, with COM1 to COM7 on. The guest looks for a UART at the seven usual
addresses and at 280h, 288h, 290h and 298h, turns each one's transmitter
interrupt on and reads both interrupt controllers' request registers, and sends
a byte that only a loopback plug gives back.

    usual   without the keys: the seven usual addresses and IRQs, nothing else
    moved   COM4 to COM7 at 280h to 298h, IRQs 5, 9, 10 and 11, a plug on COM5:
            nothing is left at their old addresses, each raises its own IRQ and
            no other, and the plug answers at 288h alone
    one     COM6 with an address and no IRQ, COM7 with an IRQ and no address
    bad     values a port can't have are ignored
    board   on a board whose own chip has COM1 and COM2 (p54tp4xe) their keys
            are ignored, and COM4's isn't

How to run
----------
    python3 tests/device/serial_settings_smoke.py \\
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

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from serial_cut_smoke import assemble, boot, write_config  # noqa: E402
from char_modem_dial_smoke import HarnessError, Machine  # noqa: E402

BANNER = "SERSET READY"
PORTS = (0x3F8, 0x2F8, 0x3E8, 0x2E8, 0x2F0, 0x3E0, 0x2E0, 0x280, 0x288, 0x290, 0x298)
USUAL = {0x3F8: 4, 0x2F8: 3, 0x3E8: 4, 0x2E8: 3, 0x2F0: 11, 0x3E0: 10, 0x2E0: 9}
# The timer, the keyboard, the second controller's own request, the floppy
# drive, the clock and the hard disk ask for themselves.
OTHERS = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 6) | (1 << 8) | (1 << 14)

PENTIUM = {"machine = vli486sv2g": "machine = p54tp4xe",
           "cpu_family = i486dx2": "cpu_family = pentium_p54c",
           "cpu_speed = 66666666": "cpu_speed = 75000000",
           "cpu_multi = 2": "cpu_multi = 1.5",
           "mem_size = 4096": "mem_size = 8192",
           "gfxcard = et4000w32i_vlb": "gfxcard = vga"}

# Case: extra lines of the ports' section, the board's changes, address -> IRQ
# expected, the plug's address.
CASES = {
    "usual": ([], {}, USUAL, None),
    "moved": (["serial4_addr = 280", "serial4_irq = 5", "serial5_addr = 288", "serial5_irq = 9",
               "serial6_addr = 290", "serial6_irq = 10", "serial7_addr = 0298", "serial7_irq = 11",
               "serial5_device = loopback"], {},
              {0x3F8: 4, 0x2F8: 3, 0x3E8: 4, 0x280: 5, 0x288: 9, 0x290: 10, 0x298: 11}, 0x288),
    "one": (["serial6_addr = 298", "serial7_irq = 12"], {},
            {0x3F8: 4, 0x2F8: 3, 0x3E8: 4, 0x2E8: 3, 0x2F0: 11, 0x298: 10, 0x2E0: 12}, None),
    "bad": (["serial1_irq = 2", "serial2_irq = 13", "serial3_irq = 16", "serial4_addr = 284", "serial4_irq = 8",
             "serial5_addr = 400", "serial6_addr = F8", "serial7_addr = zz"], {}, USUAL, None),
    "board": (["serial1_addr = 280", "serial1_irq = 5", "serial2_addr = 288", "serial4_addr = 298",
               "serial4_irq = 5"], PENTIUM,
              {0x3F8: 4, 0x2F8: 3, 0x3E8: 4, 0x298: 5, 0x2F0: 11, 0x3E0: 10, 0x2E0: 9}, None),
}


def look(args, name, workdir):
    """Boot the case's machine; give address -> IRQs, and the plugs' addresses."""
    ports, board, _, _ = CASES[name]
    vmdir = os.path.join(workdir, name)
    os.mkdir(vmdir)
    write_config(vmdir, assemble(args.nasm, "serial_settings_guest.asm", vmdir),
                 ["serial%d_enabled = 1" % n for n in range(1, 8)] + ports)
    path = os.path.join(vmdir, "86box.cfg")
    with open(path) as f:
        cfg = f.read()
    for old, new in board.items():
        cfg = cfg.replace(old, new)
    with open(path, "w") as f:
        f.write(cfg)

    m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
    try:
        m.start()
        boot(m, BANNER)
        data = bytes.fromhex(m.request("memr 0x8000 %d" % (4 * len(PORTS)))["data"])
    finally:
        m.stop()
    irqs, plugs = {}, []
    for i, addr in enumerate(PORTS):
        there, first, second, back = data[4 * i:4 * i + 4]
        if there:
            rose = (first | second << 8) & ~OTHERS
            irqs[addr] = [n for n in range(16) if rose & (1 << n)]
        if back == 0x55:
            plugs.append(addr)
    return irqs, plugs


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--86box", dest="exe", required=True)
    parser.add_argument("--rompath")
    parser.add_argument("--nasm", default="nasm")
    args = parser.parse_args()

    if not shutil.which(args.nasm):
        print("%s isn't installed" % args.nasm, file=sys.stderr)
        return 2

    workdir = tempfile.mkdtemp(prefix="serset-")
    failed = []
    try:
        for name, (_, _, want, plug) in CASES.items():
            irqs, plugs = look(args, name, workdir)
            ok = irqs == {a: [i] for a, i in want.items()} and plugs == ([plug] if plug else [])
            print("%s %s: %s%s" % ("PASS" if ok else "FAIL", name,
                                   ", ".join("%Xh IRQ %s" % (a, "/".join(map(str, i)) or "none")
                                             for a, i in irqs.items()),
                                   "; plug at " + ", ".join("%Xh" % p for p in plugs) if plugs else ""),
                  flush=True)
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
