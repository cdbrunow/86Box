# IBM's serial cards for the Micro Channel

A PS/2 with the Micro Channel has one serial port on its board. Two keys put up
to two cards in it:

```
[Ports (COM & LPT)]
mca_serial_1 = ibm_dual_async
mca_serial_2 = ibm_modem
serial2_device = automation
serial3_device = loopback
```

| Value | Card | Number | Ports |
|---|---|---|---|
| `none` | None. | | |
| `ibm_dual_async` | IBM Dual Async Adapter/A | EEFFh | 2 |
| `ibm_modem` | IBM 300/1200/2400 Internal Modem/A | E016h | 1, with the emulated modem on it |

- On a machine without the bus a card is `none`, and the log says so. A name
  that isn't in the table is `none` too.
- The cards' ports are the COM ports after the board's own, in the order of the
  keys: COM2 and COM3 for a dual card in a PS/2, COM4 for a modem card after it.
  What is on them is `serialN_device`, as ever, and automation knows them by
  those numbers. They are enabled whatever `serialN_enabled` says, and
  `serialN_addr` and `serialN_irq` don't move them. The modem card's port has
  `char_modem` whatever `serialN_device` says, with its settings in
  `[Standard Hayes-compliant Modem #N]`.
- The UARTs are NS16550As.
- Where the guest finds a port is up to the card's register 102h, which the BIOS
  fills in at each start from what the Reference Diskette saved:

  | Bits | |
  |---|---|
  | 0 | 1: the card is on. 0, or a reset, takes its ports off the bus. |
  | 1 to 3 | The port, or the dual card's connector 1: Serial 1 to 8, less one. |
  | 4 to 6 | The dual card's connector 2, likewise. |
  | 7 | 1 in all of the diskette's choices for connector 2. Kept, without an effect. |

  Serial 1 is 3F8h with IRQ 4 and Serial 2 is 2F8h; 3 to 8 are 3220h, 3228h,
  4220h, 4228h, 5220h and 5228h; all but the first have IRQ 3, which they can
  share. There are no registers 103h to 107h.
- The cards take the first free places on the bus, after a memory card and a
  sound card and before network, disk and SCSI cards. A PS/2 whose saved
  configuration has another card in a place stops with 165.
- `--dump-catalog` lists the cards as `mca_serial`. The Settings dialog doesn't
  show the keys, but keeps them.

The registers are as IBM's adapter description files `@EEFF.ADF` and
`@E016.ADF` have them. `tests/device/mca_serial_test.c` checks them, and
`tests/device/mca_serial_smoke.py` both cards in two PS/2s.
