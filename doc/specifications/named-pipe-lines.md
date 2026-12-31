# Handshake lines on the Named Pipe (COM) backend

The Named Pipe (COM) backend carries a serial port's data through two
FIFOs, `<path>.out` (86Box writes) and `<path>.in` (86Box reads). With the
`lines` option (Settings: "Carry handshake lines") it also carries the
modem control lines, through two more FIFOs, so whatever joins two ports
can wire them like a full null-modem cable (DTR to the far DSR and DCD,
RTS to the far CTS).

```ini
[Named Pipe (COM) #1]
path = /run/retrorack/vm1/com1
mode = 1
lines = 1
```

`lines` is 0 by default, and then nothing changes: no other files, and the
guest sees DSR and DCD while `.in` is open and CTS while `.out` has a
reader, as before. It is for COM ports only, and only on Linux and macOS:
the Windows named pipe backend doesn't have it, and the LPT backend
ignores it. It does nothing when `path` is a terminal (PTY mode).

## Control FIFOs

These names are for server mode. In client mode 86Box swaps them, as it
does `.in` and `.out`.

| FIFO | Direction | Bits |
|---|---|---|
| `<path>.ctl.out` | 86Box writes | `0x01` DTR, `0x02` RTS, `0x40` BREAK, as the guest sets them |
| `<path>.ctl.in` | 86Box reads | `0x10` CTS, `0x20` DSR, `0x40` RI, `0x80` DCD, as the guest should see them |

Each byte is the whole state of the lines, not a change. Other bits are
ignored, and must be 0.

86Box writes a `.ctl.out` byte:

- when it opens the FIFO (so the reader knows where things stand),
- whenever the guest changes DTR, RTS or BREAK,
- every 2 seconds while the FIFO is open, as a keepalive,
- `0x00` when the port is closed (86Box exits, or the backend is changed
  or reconfigured in Settings), if the FIFO is open then.

86Box reads `.ctl.in` without ever waiting, takes everything there is and
keeps the last byte. That byte is ANDed with the data FIFOs' state: DSR,
DCD and RI only while `.in` is open, CTS only while `.out` has a reader.
Until the first `.ctl.in` byte arrives, the guest sees none of the four.
When the writer closes `.ctl.in`, the last byte stays in effect: send
`0x00` first to drop the lines. A new writer can open it at any time.

The guest sees a change within one poll of the status lines (normally a
few tens of milliseconds); bytes faster than that are coalesced.

## Connecting

The control FIFOs are created (`mkfifo`, if missing), opened and reopened
like the data FIFOs, under the same `mode` and `reconnect` options.
`.ctl.out` is opened when something has it open for reading; until then
86Box tries again on later polls (twice a second at most), and the line
state is sent as soon as it opens. If the reader goes away, 86Box closes
`.ctl.out` and waits for the next one the same way (with `reconnect`
off, it doesn't).
