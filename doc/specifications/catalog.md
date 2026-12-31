# Machine and device catalog (`--dump-catalog`)

`86Box --dump-catalog > catalog.json` prints the machines, CPUs and
devices this build knows as one JSON document, and exits (status 0, or 1
if writing failed). It starts no machine, reads no configuration and
opens no window (with Qt, the `offscreen` platform is used unless
`QT_QPA_PLATFORM` says otherwise), so it needs no display. Log lines go
to stderr, or to the `--logfile`.

It is for tools that write `86box.cfg` files: every `internal_name` is
the string the configuration file stores, and `available` and the bus
checks are the ones the Settings dialog uses. ROM availability depends on
the ROM paths, so pass the same `--rompath` (or run from the same place)
as the VMs will. It takes a fraction of a second.

## Layout

```json
{
  "format": 1,
  "emulator": { "name": "86Box", "version": "7.0", "version_full": "...",
                "build": null, "git_hash": null, "release": true },
  "machine_types": [ { "id": 0, "name": "None" }, ... ],
  "cpu_families": [ ... ],
  "devices": { "video": [ ... ], "sound": [ ... ], ... },
  "numbered_sections": [ "video", "sound", ... ],
  "bus_requirements": [ ["isa"], ["isa", "isa16"], ... ],
  "machines": [ ... ]
}
```

`format` goes up when a field changes meaning; new fields may be added
without it.

### Machines

| Field | |
|---|---|
| `internal_name` | `[Machine] machine` |
| `name` | As in Settings. |
| `type` | Index into `machine_types` (the Settings "Machine type" list). |
| `available` | Its ROMs are present: Settings lists only these. |
| `bus` | The machine's buses and ports (`isa`, `isa16`, `pci`, `agp`, `vlb`, `mca`, `eisa`, `ps2`, `at_kbc`, ...). |
| `ram` | `min_kb`, `max_kb`, `step_kb`: `[Machine] mem_size` is in KB. |
| `onboard` | On-board hardware: `video`, `video_only` (no video card can be added), `sound`, `network`, `network2`, `hdc`, `scsi`, `fdc`, `usb`, `keyboard`, `mouse`, `gameport`, `cartridge`, `apm`, `acpi`, `no_fpu_socket`. |
| `meets` | Indexes into `bus_requirements` that this machine satisfies. |
| `cpu_families` | The eligible families, each with `internal_name` and `cpus`, the indexes of its eligible CPUs in the top-level family's `cpus`. |
| `config_section`, `config` | The machine's own options (BIOS version and the like), if it has any. |

### CPU families

`cpu_families[]` has `internal_name` (`[Machine] cpu_family`),
`manufacturer`, `name`, and `cpus[]`: `name`, `speed` and `multi`
(`[Machine] cpu_speed` and `cpu_multi`, which together pick the CPU),
and `fpus[]` with the `internal_name` for `[Machine] fpu_type`.

### Devices

`devices` has one list per kind, in Settings order:

| List | Configuration key |
|---|---|
| `video` | `[Video] gfxcard` (`gfxcard_2` and on for more) |
| `sound` | `[Sound] sndcard`, `sndcard2` to `sndcard4` |
| `network` | `[Network] net_01_card` to `net_04_card` |
| `hdc` | `[Storage controllers] hdc_1` and on |
| `scsi` | `[Storage controllers] scsicard_1` and on |
| `fdc` | `[Storage controllers] fdc` |
| `serial_backends` | `[Ports (COM & LPT)] serial1_device` and on |
| `mca_serial` | `[Ports (COM & LPT)] mca_serial_1` and `mca_serial_2` |
| `keyboard` | `[Input devices] keyboard_type` |
| `mouse` | `[Input devices] mouse_type` |
| `isartc` | `[Other peripherals] isartc_type` |

Each device has `internal_name`, `name`, `bus`, `available` (its ROMs or
host support are present), and `requires`: an index into
`bus_requirements`, or `null` for a device that fits any machine. A
device can be put in a machine when `requires` is `null` or is in the
machine's `meets`. This is the same check Settings makes, including its
special cases (machines whose PCI or AGP bus is internal only, USB cards).

`none` and `internal` are in the lists as in Settings. Settings offers
`internal` only when the machine has the matching `onboard` entry (for
`hdc`, only in the first slot).

A device with options has `config_section`, the name of its section in
the configuration file, and `config`. For the kinds listed in
`numbered_sections` (video, sound, network, hdc, scsi, serial backends)
the section is `config_section` followed by ` #<n>`, `<n>` being the slot
from 1: `[Sound Blaster 16 #1]` for `sndcard`, `[NE2000 Compatible #2]`
for `net_02_card`, `[Standard Hayes-compliant Modem #1]` for
`serial1_device`. The others, and machines, use `config_section` as it
is.

### Configuration options

Each `config[]` entry is one key in that section:

| Field | |
|---|---|
| `name` | The key. |
| `description` | As in Settings. |
| `type` | `int`, `binary` (0 or 1), `selection`, `spinner`, `memory`, `midi_out`, `midi_in` (host devices, by number), `string`, `strhex`, `fname` (a file path), `bios`, `serport` (host serial port), `keycard`, `hex16` and `hex20` (written in hex), `mac`. |
| `default` | A number, or a string for the string types; none for `mac` (generated). |
| `bios_dependent` | Shown only for some BIOS versions. |
| `selection` | For `selection`, `memory`, `hex16` and `hex20`: `description` and `value`, the value to write. |
| `spinner` | `min`, `max`, `step`. |
| `file_filter` | For `fname`, the Settings file dialog's filter. |
| `bios` | For `bios`: `internal_name` (the value to write), `name`, and `available` (its ROM files are present). |
