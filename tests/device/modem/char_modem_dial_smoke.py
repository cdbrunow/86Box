#!/usr/bin/env python3
"""End-to-end smoke test of the char_modem `listen_addr` and `dial_allow` keys,
and of telephone numbers written with punctuation finding a phonebook entry.

What it checks
--------------
It boots a real machine (vli486sv2g) headless from a floppy whose boot sector
is a dumb terminal on COM1 (char_modem_dial_term.asm), types AT commands into
it through the automation socket and reads the modem's answers off the text
screen. Python listeners on 127.0.0.1 stand in for the far end of a call:
"gateway" (accepts and sends HELLO-GATEWAY) and "other" (counts connections).

Restricted machine: COM1's modem has
    listen_addr = 127.0.0.1
    dial_allow  = 127.0.0.1:<gateway port>
    phonebook_file mapping 5550142 -> gateway and 5550199 -> other

    a  ATDT127.0.0.1:<gateway>      CONNECT, HELLO-GATEWAY, then
                                    `serial hangup 1` gives NO CARRIER
    b  ATDT5550142 (phonebook)      CONNECT
    c  ATDT127.0.0.1:<other>        NO CARRIER, other listener untouched
    d  ATDT5550199 (phonebook)      NO CARRIER, other listener untouched
    e  ATDT127.0.0.1:<listen_port>  NO CARRIER (the modem's own port)
    f  ATDTlocalhost:<gateway>      NO CARRIER (host names are refused)
    g  ATDT0.0.0.0                  NO CARRIER (no virtual ISP)
    h  ATDT0.0.0.0:<gateway>        NO CARRIER
    i  ATDT10.255.255.1:23          NO CARRIER within 20 s
    l  ATDT555-0142 (phonebook)     CONNECT (`-` is ignored in the lookup)
    m  ATDT(555) 0142 (phonebook)   CONNECT (parentheses and space too)
    n  ATDT555-0143 (no entry)      NO CARRIER, no listener touched
    o  ATDT555-0199 (phonebook)     NO CARRIER (other port, not allowed)
    p  a caller connects to listen_port, the guest answers (ATA):
       CONNECT; after 1.5 s of quiet `+++` and 1.5 s more gives OK
       (S12 50: 1 s guard time), then ATH0 gives NO CARRIER and the
       caller's connection closes
    q  the same escape and ATH0 in a call the guest dialled (gateway)
    r  as p, but a lone `+` and 1.5 s of quiet come first: the short
       sequence is abandoned and the `+++` after it still gives OK
    j  listen socket bound to 127.0.0.1 only (/proc/net/tcp shows
       0100007F, not 00000000), and a connect to the host's
       non-loopback IPv4 address on listen_port is refused

Recordings machine (case s, only with --assetpath): COM1's modem has
sound_standard = 5 (V.32bis), and 86Box gets --assetpath, a folder with
sounds/modem/ as Carrier Detect's `cdtool sounds import` writes it:
    s  `audio start`, a caller connects to listen_port, the guest answers
       at RING (ATA): CONNECT comes as long after the ATA's Enter
       (emulated time) as handshake/v32bis.wav lasts (within 25 ms), plus
       the 250 ms an answering modem holds its output after carrier, and
       `modem` correlates (0.9 or more) with that file x 0.75 x 6050 (ATL2),
       starting within an audio block (25 ms) of the ATA and ending within
       50 ms of CONNECT, at the file's peak level; then `modem` is silent

Legacy machine (case k): neither key set, the old behaviour:
    k-a  ATDT127.0.0.1:<gateway>    CONNECT
    k-c  ATDT127.0.0.1:<other>      CONNECT, other listener saw it
    k-l  ATDT555-0142 (phonebook)   CONNECT
    k-j  listen socket bound to 0.0.0.0

How to run
----------
    python3 tests/device/modem/char_modem_dial_smoke.py \\
        --86box /path/to/86Box --rompath /opt/86box/roms

The 86Box build needs automation (-D AUTOMATION=ON); `nasm` must be on PATH
(or given with --nasm). By default both machines run, one after the other;
--restricted or --legacy runs one, and --only a comma-separated list of
cases (the legacy machine's k cases always run on it). --assetpath adds
the recordings machine (case s); the other machines run without an asset
path, so their modems make their sounds in code. Prints one
PASS/FAIL line per case and exits 0 when all pass, 1 when any fails, 2
when the harness itself can't run (the machine doesn't boot, 86Box won't
start). A run takes a few minutes:
every call waits for the modem's simulated dialling, ring and handshake.

86Box facts used (doc/specifications/automation.md): `--headless` needs
`--automation`; `unix:<path>` endpoint; one request line, one JSON reply line;
`key down|up <set-1 scancodes>`; `text` gives `chars` as hex per row;
`panel` gives `serial[]` with `dcd`; `serial hangup <port>` replies
`was_connected`; `quit` powers off and exits 0; `--vnc-port`/`--vnc-no-pause`
for builds with the VNC renderer; replies carry `ms`, the emulated time, and
`key` replies 2 ms after its last key; `wait text` replies when the text shows; `audio start <dir>` and `audio stop` write `<dir>/modem.wav`
(16-bit stereo) and give its `start_ms` and `rate`.
"""

import argparse
import array
import json
import math
import operator
import os
import random
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

FLOPPY_SIZE = 1474560  # 3.5" 1.44 MB: 80 tracks, 2 sides, 18 sectors of 512
MODEM_SECTION = "Standard Hayes-compliant Modem #1"  # backend on COM1 is instance 1
LISTEN_PORT_MAX = 32767  # char_modem `listen_port` spinner maximum

BOOT_TIMEOUT = 120.0     # power-on to "CDTERM READY", including the CMOS stop
CONNECT_TIMEOUT = 90.0   # dial tones, ringback and handshake before CONNECT
REFUSE_TIMEOUT = 60.0    # a refused dial must end in NO CARRIER by then
QUICK_TIMEOUT = 20.0     # case i: an outside address is refused quickly
OK_TIMEOUT = 15.0

HERE = os.path.dirname(os.path.abspath(__file__))
TERM_ASM = os.path.join(HERE, "char_modem_dial_term.asm")

# Set-1 make codes for what the script types (automation.md: `key`).
SHIFT = 0x2A
ENTER = 0x1C
ESC = 0x01
F1 = 0x3B
_PLAIN = {}
for _row, _base in (("1234567890-=", 0x02), ("qwertyuiop", 0x10),
                    ("asdfghjkl;", 0x1E), ("zxcvbnm,./", 0x2C)):
    for _i, _ch in enumerate(_row):
        _PLAIN[_ch] = _base + _i
_PLAIN[" "] = 0x39
_SHIFTED = {"+": _PLAIN["="], ":": _PLAIN[";"], "!": _PLAIN["1"],
            "(": _PLAIN["9"], ")": _PLAIN["0"]}


def scancodes(ch):
    """Return (shift needed, make code) for one character to type."""
    if ch in _PLAIN:
        return False, _PLAIN[ch]
    if ch.isalpha() and ch.lower() in _PLAIN:
        return True, _PLAIN[ch.lower()]
    if ch in _SHIFTED:
        return True, _SHIFTED[ch]
    raise ValueError("no scancode for %r" % ch)


class HarnessError(Exception):
    """The harness itself failed (86Box didn't start, the guest didn't boot)."""


# --------------------------------------------------------------------------
# The far end of a call.

class Listener:
    """A TCP listener on 127.0.0.1 that counts connections.

    With a greeting it sends it on every connection and keeps the connection
    open until the peer closes it, like a BBS gateway would.
    """

    def __init__(self, name, greeting=None):
        self.name = name
        self.greeting = greeting
        self.count = 0
        self.closed = 0
        self._lock = threading.Lock()
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.bind(("127.0.0.1", 0))
        self._sock.listen(8)
        self.port = self._sock.getsockname()[1]
        self._conns = []
        self._stop = False
        threading.Thread(target=self._accept_loop, daemon=True).start()

    def _accept_loop(self):
        while not self._stop:
            try:
                conn, _ = self._sock.accept()
            except OSError:
                return
            with self._lock:
                self.count += 1
                self._conns.append(conn)
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    def _serve(self, conn):
        try:
            if self.greeting:
                conn.sendall(self.greeting)
            while conn.recv(4096):
                pass
        except OSError:
            pass
        finally:
            conn.close()
            with self._lock:
                self.closed += 1

    def connections(self):
        with self._lock:
            return self.count

    def closed_count(self):
        """How many connections have ended (the peer closed them)."""
        with self._lock:
            return self.closed

    def close(self):
        self._stop = True
        self._sock.close()
        with self._lock:
            for conn in self._conns:
                try:
                    conn.close()
                except OSError:
                    pass


class Caller:
    """A TCP client calling the modem's listen_port, as the gateway would.

    It records what it receives and whether the modem closed the connection.
    """

    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.received = b""
        self.closed = False
        self._lock = threading.Lock()
        threading.Thread(target=self._read_loop, daemon=True).start()

    def _read_loop(self):
        self.sock.settimeout(None)
        try:
            while True:
                chunk = self.sock.recv(4096)
                if not chunk:
                    break
                with self._lock:
                    self.received += chunk
        except OSError:
            pass
        with self._lock:
            self.closed = True

    def send(self, data):
        self.sock.sendall(data)

    def data(self):
        with self._lock:
            return self.received

    def is_closed(self):
        with self._lock:
            return self.closed

    def wait_closed(self, timeout):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.is_closed():
                return True
            time.sleep(0.1)
        return self.is_closed()

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


# --------------------------------------------------------------------------
# 86Box and its automation socket.

class Machine:
    """One 86Box process run headless, driven over its automation socket."""

    def __init__(self, exe, rompath, vmdir, log, assetpath=None):
        self.vmdir = vmdir
        self.sock_path = os.path.join(vmdir, "automation.sock")
        self.log_path = os.path.join(vmdir, "86box.log")
        self.log = log
        self.proc = None
        self.sock = None
        self._buf = b""
        cmd = [exe, "--headless", "--automation", "unix:" + self.sock_path,
               "--vnc-port", str(free_port()), "--vnc-no-pause",
               "-P", vmdir]
        if rompath:
            cmd += ["-R", rompath]
        if assetpath:
            cmd += ["--assetpath", assetpath]
        self.cmd = cmd

    def start(self):
        self.log("starting: " + " ".join(self.cmd))
        logf = open(self.log_path, "wb")
        self.proc = subprocess.Popen(self.cmd, stdout=logf, stderr=subprocess.STDOUT,
                                     stdin=subprocess.DEVNULL, start_new_session=True)
        logf.close()
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                raise HarnessError("86Box exited with code %d at start (log: %s)"
                                   % (self.proc.returncode, self.log_path))
            if os.path.exists(self.sock_path):
                try:
                    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    s.connect(self.sock_path)
                    self.sock = s
                    self.sock.settimeout(60)
                    return
                except OSError:
                    s.close()
            time.sleep(0.2)
        raise HarnessError("automation socket never appeared (log: %s)" % self.log_path)

    def request(self, line):
        """Send one request line and return its JSON reply."""
        self.sock.sendall(line.encode("ascii") + b"\n")
        while b"\n" not in self._buf:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise HarnessError("automation socket closed after %r" % line)
            self._buf += chunk
        reply, self._buf = self._buf.split(b"\n", 1)
        msg = json.loads(reply)
        if msg.get("fatal"):
            raise HarnessError("86Box fatal error: %s" % msg.get("error"))
        return msg

    def press(self, code, shift=False):
        """Press and release one key, with Shift held around it if asked."""
        downs = ([SHIFT] if shift else []) + [code]
        ups = [code] + ([SHIFT] if shift else [])
        self.request("key down " + " ".join("0x%x" % c for c in downs))
        self.request("key up " + " ".join("0x%x" % c for c in ups))

    def type(self, text, enter=True):
        for ch in text:
            shift, code = scancodes(ch)
            self.press(code, shift)
        if enter:
            self.press(ENTER)

    def screen(self):
        """The text screen as a list of rows (CP437 bytes decoded as Latin-1)."""
        reply = self.request("text")
        if not reply.get("ok"):
            return []
        return [bytes.fromhex(row).decode("latin-1").rstrip()
                for row in reply.get("chars", [])]

    def dcd(self):
        """Whether the guest sees carrier on COM1."""
        reply = self.request("panel")
        for port in reply.get("serial", []):
            if port.get("port") == 1:
                return bool(port.get("dcd"))
        return False

    def stop(self):
        """Power off with `quit`; signal and then kill only if that fails."""
        if self.proc is None:
            return
        if self.proc.poll() is None and self.sock is not None:
            try:
                self.sock.settimeout(5)
                self.request("quit")
            except (OSError, HarnessError, ValueError):
                pass
        for sig, wait in ((None, 15), (signal.SIGTERM, 10), (signal.SIGKILL, 5)):
            if sig is not None and self.proc.poll() is None:
                self.log("86Box still running, sending %s" % sig.name)
                self.proc.send_signal(sig)
            try:
                self.proc.wait(wait)
                break
            except subprocess.TimeoutExpired:
                continue
        if self.sock is not None:
            self.sock.close()
            self.sock = None
        self.log("86Box exited with code %s" % self.proc.returncode)


# --------------------------------------------------------------------------
# Helpers.

def free_port(lo=None, hi=None):
    """A TCP port nothing on this host listens on, in [lo, hi] if given."""
    for _ in range(200):
        port = 0 if lo is None else random.randint(lo, hi)
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            s.bind(("0.0.0.0", port))
            return s.getsockname()[1]
        except OSError:
            continue
        finally:
            s.close()
    raise HarnessError("no free TCP port")


def host_ipv4():
    """The host's non-loopback IPv4 address, or None. Sends no packet."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("10.255.255.1", 9))
        addr = s.getsockname()[0]
    except OSError:
        return None
    finally:
        s.close()
    return None if addr.startswith("127.") or addr == "0.0.0.0" else addr


def tcp_listen_addrs(port):
    """Local addresses (hex, as /proc/net/tcp writes them) LISTENing on port."""
    found = []
    for path in ("/proc/net/tcp", "/proc/net/tcp6"):
        try:
            with open(path) as f:
                lines = f.readlines()[1:]
        except OSError:
            continue
        for line in lines:
            fields = line.split()
            addr, hexport = fields[1].split(":")
            if fields[3] == "0A" and int(hexport, 16) == port:
                found.append(addr)
    return found


def build_floppy(nasm, workdir):
    """Assemble the terminal boot sector and make a 1.44 MB image of it."""
    bin_path = os.path.join(workdir, "term.bin")
    subprocess.run([nasm, "-f", "bin", "-o", bin_path, TERM_ASM], check=True)
    with open(bin_path, "rb") as f:
        sector = f.read()
    if len(sector) != 512 or sector[510:] != b"\x55\xaa":
        raise HarnessError("boot sector is %d bytes or lacks 55AA" % len(sector))
    img = os.path.join(workdir, "term.img")
    with open(img, "wb") as f:
        f.write(sector + bytes(FLOPPY_SIZE - 512))
    return img


def write_config(vmdir, floppy, modem_keys):
    """Write 86box.cfg: vli486sv2g, ET4000/W32i, A: 1.44 MB, modem on COM1."""
    lines = [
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
        "serial1_enabled = 1",
        "serial1_device = char_modem",
        "serial2_enabled = 0",
        "serial3_enabled = 0",
        "serial4_enabled = 0",
        "lpt1_enabled = 0",
        "lpt2_enabled = 0",
        "lpt3_enabled = 0",
        "",
        "[%s]" % MODEM_SECTION,
    ]
    lines += ["%s = %s" % kv for kv in modem_keys]
    with open(os.path.join(vmdir, "86box.cfg"), "w") as f:
        f.write("\n".join(lines) + "\n")


def tail(rows, n=4):
    """The last n non-empty screen rows, joined for a FAIL line."""
    rows = [r.strip() for r in rows if r.strip()]
    return " | ".join(rows[-n:]) or "(empty screen)"


# --------------------------------------------------------------------------
# The terminal session.

class Terminal:
    """AT commands typed into the guest terminal, answers read off the screen."""

    def __init__(self, machine, log):
        self.m = machine
        self.log = log

    def boot(self):
        """Wait for the terminal banner, pressing F1 at the BIOS CMOS stop."""
        deadline = time.monotonic() + BOOT_TIMEOUT
        last_f1 = 0.0
        while time.monotonic() < deadline:
            rows = self.m.screen()
            text = "\n".join(rows)
            if "CDTERM READY" in text:
                self.log("terminal is up")
                return
            # A new VM directory has no CMOS: Award stops with
            # "CMOS checksum error - Defaults loaded" and "Press F1 to continue".
            if "F1" in text and time.monotonic() - last_f1 > 3:
                self.log("BIOS waits for F1; pressing it")
                self.m.press(F1)
                last_f1 = time.monotonic()
            time.sleep(0.5)
        raise HarnessError("terminal never started; screen: " + tail(self.m.screen()))

    def wait_for(self, patterns, timeout):
        """Poll the screen until one of patterns shows; return (pattern, rows, s)."""
        start = time.monotonic()
        rows = []
        while time.monotonic() - start < timeout:
            rows = self.m.screen()
            text = "\n".join(rows)
            for p in patterns:
                if p in text:
                    return p, rows, time.monotonic() - start
            time.sleep(0.25)
        return None, rows, time.monotonic() - start

    def wait_ok(self, timeout=OK_TIMEOUT):
        """Wait for a line that is exactly OK."""
        start = time.monotonic()
        while time.monotonic() - start < timeout:
            if any(r.strip() == "OK" for r in self.m.screen()):
                return True
            time.sleep(0.25)
        return False

    def clear(self):
        """Esc: the terminal clears the screen (and sends nothing)."""
        self.m.press(ESC)
        time.sleep(0.2)

    def command(self, cmd):
        """Clear the screen, then type cmd and Enter."""
        self.clear()
        self.m.type(cmd)

    def reset(self):
        """Bring the modem back to idle command mode, whatever it was doing.

        `serial hangup 1` ends a call or a dial in progress; the escape
        sequence and ATH0 end a call the far end can't hang up (the virtual
        ISP); ATZ resets. Fails the run if the modem doesn't answer OK.
        """
        self.m.request("serial hangup 1")
        self.wait_for(["NO CARRIER"], 3)
        time.sleep(1.5)                   # S12 guard time before +++
        self.clear()
        self.m.type("+++", enter=False)
        time.sleep(1.5)                   # and after it
        self.m.type("ATH0")
        self.wait_ok(5)
        for _ in range(3):
            self.command("ATZ")
            if self.wait_ok():
                break
        else:
            raise HarnessError("modem doesn't answer ATZ; screen: " + tail(self.m.screen()))
        deadline = time.monotonic() + 10
        while self.m.dcd() and time.monotonic() < deadline:
            time.sleep(0.25)
        if self.m.dcd():
            raise HarnessError("carrier still up after reset")
        self.clear()


# --------------------------------------------------------------------------
# The cases.

class Results:
    """PASS/FAIL lines, printed as they come."""

    def __init__(self):
        self.failed = []
        self.count = 0

    def report(self, name, ok, detail):
        self.count += 1
        if not ok:
            self.failed.append(name)
        print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail), flush=True)


def case_dial(term, res, name, number, expect, timeout, listeners, greeting=None):
    """Dial number; expect "CONNECT" or "NO CARRIER".

    listeners maps a Listener to the number of new connections it must see
    (refused dials: 0 everywhere). With greeting, it must reach the screen
    after CONNECT. The modem is reset afterwards whatever happened.
    """
    before = {lst: lst.connections() for lst in listeners}
    term.command("ATDT" + number)
    got, rows, secs = term.wait_for(["CONNECT", "NO CARRIER", "BUSY", "ERROR"], timeout)
    problems = []
    if got is None:
        problems.append("no result in %.0f s" % secs)
    elif got != expect:
        problems.append("want %s" % expect)
    if got == "CONNECT" and greeting:
        seen, rows, _ = term.wait_for([greeting], 10)
        if not seen:
            problems.append("%s never shown" % greeting)
    time.sleep(0.5)  # let a connect the modem made reach the listener
    for lst, want in listeners.items():
        new = lst.connections() - before[lst]
        if new != want:
            problems.append("%s listener saw %d connection(s), want %d" % (lst.name, new, want))
    detail = "ATDT%s -> %s" % (number, got or "nothing")
    if got:
        detail += " after %.1f s" % secs
    if problems:
        detail += "; " + "; ".join(problems) + "; screen: " + tail(rows)
    res.report(name, not problems, detail)
    term.reset()
    return got


def case_hangup(term, res, name, gateway, number):
    """Dial the gateway, then end the call from the far end with `serial hangup`."""
    before = gateway.connections()
    term.command("ATDT" + number)
    got, rows, secs = term.wait_for(["CONNECT", "NO CARRIER", "BUSY", "ERROR"], CONNECT_TIMEOUT)
    problems = []
    if got != "CONNECT":
        problems.append("got %s after %.1f s" % (got or "nothing", secs))
    else:
        seen, rows, _ = term.wait_for(["HELLO-GATEWAY"], 10)
        if not seen:
            problems.append("HELLO-GATEWAY never shown")
        if gateway.connections() - before != 1:
            problems.append("gateway saw %d connection(s)" % (gateway.connections() - before))
        reply = term.m.request("serial hangup 1")
        if not reply.get("was_connected"):
            problems.append("serial hangup: was_connected false (%s)" % reply)
        nc, rows, _ = term.wait_for(["NO CARRIER"], 10)
        if not nc:
            problems.append("no NO CARRIER after serial hangup")
        deadline = time.monotonic() + 5
        while term.m.dcd() and time.monotonic() < deadline:
            time.sleep(0.25)
        if term.m.dcd():
            problems.append("DCD still up after hang-up")
    detail = "ATDT%s -> %s after %.1f s, HELLO-GATEWAY, serial hangup -> NO CARRIER" % (
        number, got or "nothing", secs)
    if problems:
        detail = "ATDT%s: " % number + "; ".join(problems) + "; screen: " + tail(rows)
    res.report(name, not problems, detail)
    term.reset()


GUARD = 1.5  # seconds of quiet either side of +++ (S12 50 is 1 s)


def escape_and_hang_up(term, problems, closed, stray=None):
    """In a call: guard, +++, guard, expect OK; then ATH0 ends the call.

    With stray, it is sent after a first guard and followed by another, as a
    sequence left short. ATH0 in a call answers NO CARRIER (not OK). closed()
    says whether the far end saw the connection close.
    """
    time.sleep(GUARD)
    term.clear()
    if stray:
        term.m.type(stray, enter=False)
        time.sleep(GUARD)
    term.m.type("+++", enter=False)
    time.sleep(GUARD)
    if not term.wait_ok(5):
        problems.append("no OK after +++ (dcd %s)" % term.m.dcd())
        return
    term.command("ATH0")
    got, _, _ = term.wait_for(["NO CARRIER", "OK"], 10)
    if got != "NO CARRIER":
        problems.append("ATH0 -> %s, want NO CARRIER" % (got or "nothing"))
    deadline = time.monotonic() + 5
    while not closed() and time.monotonic() < deadline:
        time.sleep(0.1)
    if not closed():
        problems.append("far end's connection still open after ATH0")
    if term.m.dcd():
        problems.append("DCD still up after ATH0")


def case_escape_answered(term, res, name, listen_port, stray=None):
    """A caller connects to listen_port; the guest answers, escapes and hangs up."""
    caller = Caller(listen_port)
    problems = []
    rows = []
    try:
        got, rows, _ = term.wait_for(["RING"], 15)
        if not got:
            problems.append("no RING")
        else:
            term.command("ATA")
            got, rows, secs = term.wait_for(["CONNECT", "NO CARRIER", "ERROR"], CONNECT_TIMEOUT)
            if got != "CONNECT":
                problems.append("ATA -> %s" % (got or "nothing"))
            else:
                caller.send(b"HELLO-CALLER\r\n")
                seen, rows, _ = term.wait_for(["HELLO-CALLER"], 10)
                if not seen:
                    problems.append("caller's bytes never shown")
                escape_and_hang_up(term, problems, caller.is_closed, stray)
                if b"+++" not in caller.data():
                    problems.append("caller never got +++ (got %r)" % caller.data()[-40:])
        rows = term.m.screen()
    finally:
        caller.close()
    detail = "RING, ATA -> CONNECT, %sguard +++ guard -> OK, ATH0 -> NO CARRIER, caller closed" % (
        "guard %s " % stray if stray else "")
    if problems:
        detail = "; ".join(problems) + "; screen: " + tail(rows)
    res.report(name, not problems, detail)
    term.reset()


def case_escape_dialled(term, res, name, gateway, number):
    """The guest dials the gateway, escapes and hangs up."""
    before = gateway.closed_count()
    problems = []
    term.command("ATDT" + number)
    got, rows, secs = term.wait_for(["CONNECT", "NO CARRIER", "BUSY", "ERROR"], CONNECT_TIMEOUT)
    if got != "CONNECT":
        problems.append("ATDT -> %s" % (got or "nothing"))
    else:
        term.wait_for(["HELLO-GATEWAY"], 10)
        escape_and_hang_up(term, problems, lambda: gateway.closed_count() > before)
        rows = term.m.screen()
    detail = "ATDT%s -> CONNECT, guard +++ guard -> OK, ATH0 -> NO CARRIER, gateway closed" % number
    if problems:
        detail = "ATDT%s: " % number + "; ".join(problems) + "; screen: " + tail(rows)
    res.report(name, not problems, detail)
    term.reset()


def case_bind(res, name, listen_port, want_loopback_only):
    """Check where the modem's listen socket is bound, from /proc/net/tcp."""
    addrs = tcp_listen_addrs(listen_port)
    problems = []
    want = "0100007F" if want_loopback_only else "00000000"
    if addrs != [want]:
        problems.append("LISTEN on port %d at %s, want [%s]" % (listen_port, addrs or "nothing", want))
    ip = host_ipv4()
    probe = "no non-loopback IPv4 address to probe"
    if ip:
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.settimeout(5)
        try:
            s.connect((ip, listen_port))
            outcome = "accepted"
        except ConnectionRefusedError:
            outcome = "refused"
        except OSError as e:
            outcome = "error (%s)" % e
        finally:
            s.close()
        probe = "connect to %s:%d %s" % (ip, listen_port, outcome)
        if outcome != ("refused" if want_loopback_only else "accepted"):
            problems.append(probe)
    detail = "listen socket %s; %s" % (addrs, probe)
    if problems:
        detail += "; " + "; ".join(problems)
    res.report(name, not problems, detail)


# Case s: the recorded handshake.

HANDSHAKE_WAV = "sounds/modem/handshake/v32bis.wav"
SPEAKER_ATL2 = 11000 * 0.55   # modem_sound_get_buffer's gain after ATZ
HANDSHAKE_FACTOR = 0.75       # a handshake recording's factor
AUDIO_BLOCK_MS = 25           # the stream is made in blocks of about 20 ms, and an event the
                              # modem's speaker takes in a block sounds from its start,
                              # so the handshake can start up to a block before ATA
ANSWER_WARMUP_MS = 250        # char_modem's in_warmup: an answering modem holds its
                              # output to the DTE, CONNECT included, this long after
                              # the handshake ends and carrier comes up


def read_wav(path):
    """(rate, channels, samples) of a 16-bit PCM WAV (first fmt and data chunks)."""
    with open(path, "rb") as f:
        b = f.read()
    if b[:4] != b"RIFF" or b[8:12] != b"WAVE":
        raise HarnessError("%s isn't a WAV" % path)
    i, rate, ch, data = 12, None, None, None
    while i + 8 <= len(b):
        cid, size = b[i:i + 4], int.from_bytes(b[i + 4:i + 8], "little")
        if cid == b"fmt " and rate is None:
            ch = int.from_bytes(b[i + 10:i + 12], "little")
            rate = int.from_bytes(b[i + 12:i + 16], "little")
            if int.from_bytes(b[i + 22:i + 24], "little") != 16:
                raise HarnessError("%s isn't 16-bit" % path)
        elif cid == b"data" and data is None:
            data = b[i + 8:i + 8 + size]
        i += 8 + size + (size & 1)
    if rate is None or data is None:
        raise HarnessError("%s has no fmt or data chunk" % path)
    samples = array.array("h")
    samples.frombytes(data[:len(data) // 2 * 2])
    if sys.byteorder != "little":
        samples.byteswap()
    return rate, ch, samples


def correlation(sig, ref, lag, ref_energy):
    """Normalised cross-correlation of ref against sig[lag:lag + len(ref)]."""
    part = sig[lag:lag + len(ref)]
    if lag < 0 or len(part) < len(ref):
        return 0.0
    energy = sum(map(operator.mul, part, part))
    if not energy or not ref_energy:
        return 0.0
    return sum(map(operator.mul, part, ref)) / math.sqrt(energy * ref_energy)


def best_lag(sig, ref, lo, hi):
    """The lag in [lo, hi) where ref best matches sig, and its correlation.

    Every lag is tried with the first 0.5 s of ref, then the best few with all of it.
    """
    head = ref[:24000]
    head_energy = sum(map(operator.mul, head, head))
    lags = range(max(lo, 0), hi)
    near = max(lags, key=lambda k: correlation(sig, head, k, head_energy))
    ref_energy = sum(map(operator.mul, ref, ref))
    lag = max(range(max(near - 2, 0), near + 3), key=lambda k: correlation(sig, ref, k, ref_energy))
    return lag, correlation(sig, ref, lag, ref_energy)


def case_recorded_handshake(term, res, name, listen_port, assetpath, workdir):
    """Answer a call; CONNECT and `modem` follow handshake/v32bis.wav."""
    rec_rate, rec_ch, rec = read_wav(os.path.join(assetpath, HANDSHAKE_WAV))
    if rec_rate != 48000 or rec_ch != 1:
        raise HarnessError("%s isn't 48000 Hz mono" % HANDSHAKE_WAV)
    rec_ms = len(rec) * 1000 // rec_rate
    audio_dir = os.path.join(workdir, "audio")
    os.mkdir(audio_dir)
    problems = []
    rows = []
    detail = ""
    term.m.request("audio start " + audio_dir)
    caller = Caller(listen_port)
    try:
        got, rows, _ = term.wait_for(["RING"], 15)
        if not got:
            problems.append("no RING")
        else:
            term.clear()
            term.m.type("ATA", enter=False)
            # The Enter's reply comes 2 ms after the key reaches the guest, which
            # sends the CR on to the modem at once (about 1 ms at 9600 bps).
            ata_ms = term.m.request("key down 0x%x" % ENTER)["ms"] - 2
            term.m.request("key up 0x%x" % ENTER)
            reply = term.m.request("wait text 30000 CONNECT")
            if not reply.get("matched"):
                problems.append("no CONNECT within 30 s of ATA")
            else:
                connect_ms = reply["ms"] - ANSWER_WARMUP_MS  # when carrier came up
                took = connect_ms - ata_ms
                detail = "CONNECT %d ms (+ %d ms warm-up) after ATA (recording %d ms)" % (
                    took, ANSWER_WARMUP_MS, rec_ms)
                if not rec_ms <= took <= rec_ms + AUDIO_BLOCK_MS:
                    problems.append("CONNECT %d ms (+ %d ms warm-up) after ATA, want %d to %d"
                                    % (took, ANSWER_WARMUP_MS, rec_ms, rec_ms + AUDIO_BLOCK_MS))
                time.sleep(1.0)  # let the handshake's end and the silence after it be recorded
        stop = term.m.request("audio stop")
        rows = term.m.screen()
    finally:
        caller.close()
    if not problems:
        stream = [seg for seg in stop.get("segments", stop.get("streams", []))
                  if seg.get("name") == "modem"]
        if not stream:
            problems.append("audio stop: no modem stream (%s)" % stop)
        else:
            seg = stream[0]
            rate, ch, pcm = read_wav(os.path.join(audio_dir, seg.get("file") or "modem.wav"))
            left = pcm[0::ch]
            start_ms = seg.get("start_ms", stop.get("start_ms"))
            if rate != rec_rate:
                problems.append("modem is %d Hz, the recording %d Hz" % (rate, rec_rate))
            else:
                gain = HANDSHAKE_FACTOR * SPEAKER_ATL2 / 32768.0
                ref = [int(v * gain) for v in rec]
                at = int((ata_ms - start_ms) * rate / 1000)
                lag, corr = best_lag(left, ref, at - 2 * AUDIO_BLOCK_MS * rate // 1000,
                                     at + 2 * AUDIO_BLOCK_MS * rate // 1000)
                hs_start = start_ms + lag * 1000.0 / rate
                hs_end = hs_start + rec_ms
                peak = max(map(abs, left[lag:lag + len(ref)]))
                want_peak = max(map(abs, ref))
                after = left[lag + len(ref) + rate // 100:]
                detail += ("; modem matches %s x %.2f x %.0f: correlation %.3f, from %.0f ms "
                           "after ATA to %.0f ms after CONNECT, peak %d (want %d); then %s"
                           % (HANDSHAKE_WAV, HANDSHAKE_FACTOR, SPEAKER_ATL2, corr, hs_start - ata_ms,
                              hs_end - connect_ms, peak, want_peak,
                              "silent" if not any(after) else "max %d" % max(map(abs, after))))
                if corr < 0.9:
                    problems.append("correlation %.3f, want 0.9 or more" % corr)
                if abs(hs_start - ata_ms) > AUDIO_BLOCK_MS:
                    problems.append("handshake starts %.0f ms after ATA" % (hs_start - ata_ms))
                if abs(hs_end - connect_ms) > 2 * AUDIO_BLOCK_MS:
                    problems.append("handshake ends %.0f ms from CONNECT" % (hs_end - connect_ms))
                if abs(peak - want_peak) > 0.01 * SPEAKER_ATL2 + 1:
                    problems.append("peak %d, want %d" % (peak, want_peak))
                if any(after):
                    problems.append("modem not silent after the handshake")
    if problems:
        detail = "; ".join(problems) + ("; " + detail if detail else "") + "; screen: " + tail(rows)
    res.report(name, not problems, detail)
    term.reset()


def run_recordings_machine(args, res, log):
    """Boot a machine with --assetpath and sound_standard 5, and run case s."""
    workdir = tempfile.mkdtemp(prefix="cm_rec_")
    vmdir = os.path.join(workdir, "vm")
    os.mkdir(vmdir)
    floppy = build_floppy(args.nasm, workdir)
    listen_port = free_port(20000, LISTEN_PORT_MAX)
    write_config(vmdir, floppy, [("listen_port", listen_port), ("telnet_mode", 0),
                                 ("sound_standard", 5)])
    machine = Machine(args.box, args.rompath, vmdir, log, os.path.abspath(args.assetpath))
    term = Terminal(machine, log)
    try:
        print("-- recordings machine (--assetpath %s, sound_standard 5)" % args.assetpath, flush=True)
        machine.start()
        term.boot()
        term.reset()
        case_recorded_handshake(term, res, "s", listen_port, args.assetpath, workdir)
    finally:
        machine.stop()
        if args.keep:
            log("kept %s" % workdir)
        else:
            shutil.rmtree(workdir, ignore_errors=True)


def run_machine(args, res, legacy, log):
    """Boot one machine and run its cases. Always stops 86Box."""
    workdir = tempfile.mkdtemp(prefix="cm_dial_")
    vmdir = os.path.join(workdir, "vm")
    os.mkdir(vmdir)
    floppy = build_floppy(args.nasm, workdir)
    gateway = Listener("gateway", b"HELLO-GATEWAY\r\n")
    other = Listener("other")
    listen_port = free_port(20000, LISTEN_PORT_MAX)

    phonebook = os.path.join(workdir, "phonebook.txt")
    with open(phonebook, "w") as f:
        f.write("5550142 127.0.0.1:%d\n" % gateway.port)
        f.write("5550199 127.0.0.1:%d\n" % other.port)
    keys = [("listen_port", listen_port), ("telnet_mode", 0), ("phonebook_file", phonebook)]
    if not legacy:
        keys += [("listen_addr", "127.0.0.1"),
                 ("dial_allow", "127.0.0.1:%d" % gateway.port)]
    write_config(vmdir, floppy, keys)
    log("%s machine in %s: listen_port %d, gateway %d, other %d"
        % ("legacy" if legacy else "restricted", vmdir, listen_port, gateway.port, other.port))

    machine = Machine(args.box, args.rompath, vmdir, log)
    term = Terminal(machine, log)

    def want(name):
        return not args.only or name in args.only.split(",")

    gw = "127.0.0.1:%d" % gateway.port
    try:
        machine.start()
        term.boot()
        term.reset()
        both = {gateway: 0, other: 0}
        if legacy:
            print("-- legacy machine (no listen_addr, no dial_allow)", flush=True)
            case_dial(term, res, "k-a", gw, "CONNECT", CONNECT_TIMEOUT,
                      {gateway: 1, other: 0}, "HELLO-GATEWAY")
            case_dial(term, res, "k-c", "127.0.0.1:%d" % other.port, "CONNECT",
                      CONNECT_TIMEOUT, {gateway: 0, other: 1})
            case_dial(term, res, "k-l", "555-0142", "CONNECT", CONNECT_TIMEOUT,
                      {gateway: 1, other: 0}, "HELLO-GATEWAY")
            case_bind(res, "k-j", listen_port, want_loopback_only=False)
        else:
            print("-- restricted machine (listen_addr 127.0.0.1, dial_allow %s)" % gw, flush=True)
            if want("a"):
                case_hangup(term, res, "a", gateway, gw)
            if want("b"):
                case_dial(term, res, "b", "5550142", "CONNECT", CONNECT_TIMEOUT,
                          {gateway: 1, other: 0}, "HELLO-GATEWAY")
            if want("c"):
                case_dial(term, res, "c", "127.0.0.1:%d" % other.port, "NO CARRIER",
                          REFUSE_TIMEOUT, both)
            if want("d"):
                case_dial(term, res, "d", "5550199", "NO CARRIER", REFUSE_TIMEOUT, both)
            if want("e"):
                case_dial(term, res, "e", "127.0.0.1:%d" % listen_port, "NO CARRIER",
                          REFUSE_TIMEOUT, both)
            if want("f"):
                case_dial(term, res, "f", "localhost:%d" % gateway.port, "NO CARRIER",
                          REFUSE_TIMEOUT, both)
            if want("g"):
                case_dial(term, res, "g", "0.0.0.0", "NO CARRIER", REFUSE_TIMEOUT, both)
            if want("h"):
                case_dial(term, res, "h", "0.0.0.0:%d" % gateway.port, "NO CARRIER",
                          REFUSE_TIMEOUT, both)
            if want("i"):
                case_dial(term, res, "i", "10.255.255.1:23", "NO CARRIER", QUICK_TIMEOUT, both)
            if want("l"):
                case_dial(term, res, "l", "555-0142", "CONNECT", CONNECT_TIMEOUT,
                          {gateway: 1, other: 0}, "HELLO-GATEWAY")
            if want("m"):
                case_dial(term, res, "m", "(555) 0142", "CONNECT", CONNECT_TIMEOUT,
                          {gateway: 1, other: 0}, "HELLO-GATEWAY")
            if want("n"):
                case_dial(term, res, "n", "555-0143", "NO CARRIER", REFUSE_TIMEOUT, both)
            if want("o"):
                case_dial(term, res, "o", "555-0199", "NO CARRIER", REFUSE_TIMEOUT, both)
            if want("p"):
                case_escape_answered(term, res, "p", listen_port)
            if want("q"):
                case_escape_dialled(term, res, "q", gateway, gw)
            if want("r"):
                case_escape_answered(term, res, "r", listen_port, stray="+")
            # Last: on a build that listens everywhere the probe makes the modem ring.
            if want("j"):
                case_bind(res, "j", listen_port, want_loopback_only=True)
    finally:
        machine.stop()
        gateway.close()
        other.close()
        if args.keep:
            log("kept %s" % workdir)
        else:
            shutil.rmtree(workdir, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--86box", dest="box", default=shutil.which("86Box") or "86Box",
                    help="86Box executable built with automation")
    ap.add_argument("--rompath", help="ROM directory (86Box -R)")
    ap.add_argument("--nasm", default=shutil.which("nasm") or "nasm", help="nasm executable")
    which = ap.add_mutually_exclusive_group()
    which.add_argument("--legacy", action="store_true",
                       help="run only the legacy machine (neither key set)")
    which.add_argument("--restricted", action="store_true",
                       help="run only the restricted machine")
    ap.add_argument("--only", help="run only these cases, comma separated (e.g. p,q)")
    ap.add_argument("--assetpath", help="asset folder with sounds/modem/: adds case s")
    ap.add_argument("--keep", action="store_true", help="keep the temp VM directories")
    ap.add_argument("-v", "--verbose", action="store_true", help="log harness steps")
    args = ap.parse_args()

    def log(msg):
        if args.verbose:
            print("   [%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)

    res = Results()
    machines = [False, True]
    if args.legacy:
        machines = [True]
    elif args.restricted:
        machines = [False]
    try:
        for legacy in machines:
            run_machine(args, res, legacy, log)
        if args.assetpath and (not args.only or "s" in args.only.split(",")):
            run_recordings_machine(args, res, log)
    except HarnessError as e:
        print("ERROR: %s" % e, flush=True)
        return 2
    except KeyboardInterrupt:
        print("interrupted", flush=True)
        return 2
    if res.failed:
        print("%d of %d case(s) failed: %s" % (len(res.failed), res.count, " ".join(res.failed)))
        return 1
    print("all %d case(s) passed" % res.count)
    return 0


if __name__ == "__main__":
    sys.exit(main())
