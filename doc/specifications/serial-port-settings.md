# A serial port's address and IRQ

COM1 to COM7 stand at fixed addresses and IRQs unless the board has a chip of
its own for them. Two keys for each port, N from 1 to 7, move it, as the
jumpers of a multiport card do:

```
[Ports (COM & LPT)]
serial4_enabled = 1
serial4_addr = 280
serial4_irq = 5
```

| Key | Value |
|---|---|
| `serialN_addr` | The first of the port's eight addresses, hexadecimal: `100` to `3F8`, a multiple of 8. |
| `serialN_irq` | Its IRQ, decimal: 3 to 7, 9 to 12, 14 or 15. |

- Without a key the port has its usual setting: COM1 3F8h IRQ 4, COM2 2F8h
  IRQ 3, COM3 3E8h IRQ 4, COM4 2E8h IRQ 3, COM5 2F0h IRQ 11, COM6 3E0h
  IRQ 10, COM7 2E0h IRQ 9. Each key works without the other.
- A value outside those is ignored, and dropped when the configuration is
  saved.
- The keys count for ports on a card. A port that the board's own chip (a
  Super I/O chip, say) provides is where that chip puts it.
- Nothing refuses two devices at one address or on one IRQ.
- A BIOS finds a port only at the four usual addresses, so a program has to be
  told where a moved one is.
- The settings dialog doesn't show the keys, but keeps them.

`tests/device/serial_settings_smoke.py` checks them.
