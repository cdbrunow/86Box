#!/usr/bin/env python3
"""End-to-end smoke test of the `speaker` and `modem` sound streams.

A headless machine (vli486sv2g) with a Sound Blaster 16 and a modem boots
streams_guest.asm from a floppy, which sounds the PC speaker (1000 Hz) and the
Sound Blaster (500 Hz); a caller makes the modem ring. While each sounds,
`audio level` must have it in its own stream and silence in the other two.

    quiet    nothing sounds: all three streams are there, silent
    speaker  the beep is in `speaker` alone, at 1000 Hz
    modem    the ring is in `modem` alone
    card     the tone is in `main` alone, at 500 Hz
    both     beep and tone at once, each in its own stream at its own pitch
    exact    `audio stop` gives the three as sample-exact, 48000 Hz, no gap
    alone    a machine with neither card nor modem has `speaker` and no `main`
             or `modem`; pulling `main` says nothing is recorded from it

How to run
----------
    python3 tests/sound/streams_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The build needs automation (-D AUTOMATION=ON); `nasm` must be on PATH. Prints
one PASS/FAIL line per case; exits 0 when all pass, 1 when any fails, 2 when
the harness itself can't run.
"""

import argparse
import array
import base64
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "device"))
from serial_cut_smoke import assemble, boot, write_config  # noqa: E402
from char_modem_dial_smoke import (Caller, HarnessError, LISTEN_PORT_MAX, Machine,  # noqa: E402
                                   MODEM_SECTION, free_port, scancodes)

BANNER = "STREAMS READY"
STREAMS = ("speaker", "main", "modem")
LOUD, SILENT = -30.0, -80.0  # dBFS, peak


def key(m, letter):
    """Type a letter and wait until the guest has done it."""
    m.request("memw 0x4f0 00")
    m.press(scancodes(letter)[1])
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if m.request("memr 0x4f0 1")["data"] == "%02x" % ord(letter):
            time.sleep(0.8)  # let the last sound leave the 0.5 s looked at
            return
        time.sleep(0.05)
    raise HarnessError("the guest never answered %r" % letter)


def peaks(m):
    """Each stream's peak over its last 0.5 s, dBFS."""
    return {name: s["peak_db"] for name, s in m.request("audio level 500")["streams"].items()}


def only(got, *loud):
    """These of the three streams sound, and the others are there and silent."""
    return all(name in got and (got[name] > LOUD if name in loud else got[name] < SILENT)
               for name in STREAMS)


def pitch(m, stream):
    """The stream's frequency over its last 0.5 s, from its upward crossings."""
    reply = m.request("audio read %s 500" % stream)
    left = array.array("h", base64.b64decode(reply["data"]))[0::2]
    middle = (max(left) + min(left)) / 2
    ups = sum(1 for a, b in zip(left, left[1:]) if a <= middle < b)
    return ups * reply["rate"] / len(left)


def run(m, listen_port, report):
    """The cases of the machine with the card and the modem."""
    boot(m, BANNER)
    time.sleep(1)
    m.request("audio start")
    got = peaks(m)
    report("quiet", only(got), got)

    key(m, "b")
    got, hz = peaks(m), pitch(m, "speaker")
    report("speaker", only(got, "speaker") and abs(hz - 1000) < 10, "%s, %.0f Hz" % (got, hz))
    key(m, "c")

    caller = Caller(listen_port)
    try:
        ok, got = False, {}
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not ok:
            time.sleep(0.1)
            got = peaks(m)
            if got.get("modem", -120.0) > LOUD:
                ok = only(got, "modem")
                break
    finally:
        caller.close()
    report("modem", ok, got)

    m.request("serial hangup 1")  # the rings stop at once
    time.sleep(1)
    key(m, "t")
    got, hz = peaks(m), pitch(m, "main")
    report("card", only(got, "main") and abs(hz - 500) < 10, "%s, %.0f Hz" % (got, hz))

    key(m, "b")
    got, beep, tone = peaks(m), pitch(m, "speaker"), pitch(m, "main")
    report("both", only(got, "speaker", "main") and abs(beep - 1000) < 10 and abs(tone - 500) < 10,
           "%s, %.0f and %.0f Hz" % (got, beep, tone))
    key(m, "c")

    segs = {s["name"]: s for s in m.request("audio stop")["streams"]}
    got = {n: (segs[n]["rate"], segs[n]["exact"], segs[n].get("drift_frames")) for n in STREAMS if n in segs}
    report("exact", len(got) == 3 and all(rate == 48000 and exact and drift is not None and abs(drift) <= 48
                                          for rate, exact, drift in got.values()), got)


def run_alone(m, report):
    """The machine with neither."""
    boot(m, BANNER)
    m.request("audio start")
    key(m, "b")
    got, reply = peaks(m), m.request("audio pull main 0")
    report("alone", got.get("speaker", -120.0) > LOUD and "main" not in got and "modem" not in got and
           reply.get("error") == "nothing recorded from that stream", "%s, %s" % (got, reply))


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

    workdir = tempfile.mkdtemp(prefix="streams-")
    listen_port = free_port(20000, LISTEN_PORT_MAX)
    try:
        for name in ("card", "alone"):
            vmdir = os.path.join(workdir, name)
            os.mkdir(vmdir)
            source = os.path.join(HERE, "streams_guest.asm")
            if name == "card":
                write_config(vmdir, assemble(args.nasm, source, vmdir),
                             ["serial1_device = char_modem"],
                             ["[%s]" % MODEM_SECTION, "listen_port = %d" % listen_port, "telnet_mode = 0", "",
                              "[Sound]", "sndcard = sb16"])
            else:
                write_config(vmdir, assemble(args.nasm, source, vmdir), [])
            m = Machine(args.exe, args.rompath, vmdir, lambda s: None)
            try:
                m.start()
                if name == "card":
                    run(m, listen_port, report)
                else:
                    run_alone(m, report)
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
