# Where the modem listens and what it may dial

The Standard Hayes-compliant Modem (`char_modem`) answers TCP connections
on `listen_port` and dials TCP hosts with `ATD`. Two keys limit both, for
a host that runs guests it doesn't trust with its network: `listen_addr`
picks the one address the modem answers on, and `dial_allow` lists the
only addresses and ports it may dial.

```ini
[Standard Hayes-compliant Modem #1]
listen_port = 20000
listen_addr = 127.0.0.1
dial_allow = 127.0.0.1:2323, 127.0.0.1:2324
```

Both are empty by default, and then nothing changes: the modem listens on
every interface and dials anywhere, as before. They are in the device's
settings ("Listen only on this IPv4 address (empty: all)", "Dial out
only to these a.b.c.d:port (empty: any)"). The older `modem` device (`net_modem.c`) doesn't have
them.

## `listen_addr`

A dotted-quad IPv4 address: four decimal numbers from 0 to 255, without
leading zeros. The listening socket binds to that address only, so with
`127.0.0.1` only programs on the same host can call the modem.

A value that isn't such an address (a host name, `::1`, `127.1`) makes the
modem not listen at all, and the log says so. It never falls back to every
interface; only an empty value or `0.0.0.0` itself listens on all of them.

## `dial_allow`

A list of targets, separated by commas, spaces or tabs, at most 32. Each
is `a.b.c.d` or `a.b.c.d:port`, the address written as for `listen_addr`
and the port from 1 to 65535; without a port it is 23, as for `ATD`.

When the list is set, `ATD` connects only when the dialled target is one
of them:

- The target is what `ATD` would connect to: after the phonebook
  (`phonebook_file`), and after a number of 12 or more digits is made
  into an address (`ATDT1270000000012323` is `127.0.0.1:2323`). `ATDL`
  is checked the same way.
- It must be a dotted-quad address equal to an entry's, and the same
  port. A host name is never looked up: `ATDTlocalhost:2323` is refused
  even when `127.0.0.1:2323` is listed, and so are other spellings of an
  address (`127.1`, `2130706433`, `0.0.0.0`).
- A refused target gets `NO CARRIER` without a socket being made. The
  speaker plays the dial and then the busy tone, as for a connection that
  fails.
- `ATDT0.0.0.0` (and `0000`, `000000000000`), the built-in virtual ISP,
  gets `NO CARRIER` at once while the list is set. The ISP's call back
  only follows a session it started, so it never happens either.

Entries that don't parse are skipped, and the log counts them. Any value
that isn't empty counts as set, so one with no valid entry (`none`, or
only commas and spaces) refuses every dial.

An entry is compared as written: `0.0.0.0:2323` allows dialling
`0.0.0.0:2323`, which most systems connect to the local host, so list the
address the far end listens on instead.

## Tests

`modem_dial_allow_tests` checks the parser and the list (see
`tests/README.md`). `tests/device/modem/char_modem_dial_smoke.py` boots a
headless machine whose floppy is a small serial terminal, types `AT`
commands through the automation socket, and checks against the real
modem: an allowed target typed and through the phonebook; refused
targets (another port, the modem's own port, a host name, `0.0.0.0`, the
virtual ISP, a phonebook number for another port, an outside address);
`listen_addr = 127.0.0.1`; and the old behaviour without the keys. The
12-digit form, `ATDL`, `;` and the values that refuse everything are
covered by the unit tests' parser cases or not at all end to end.
