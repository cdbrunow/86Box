# The modem speaker's recordings

The modem's speaker (`modem_sound.c`, shared by the Standard
Hayes-compliant Modem `char_modem` and the older `modem` device) makes its
sounds in code: the dial tone, DTMF digits, ringback, the busy tone, its
own ring and the handshake. When recordings of them are in the asset
paths (`--assetpath`), it plays those instead, with the same timing and
the same `ATM` and `ATL`, and an answered or dialled call's `CONNECT`
comes when the handshake's recording ends.

## The files

The first modem that starts reads them, through `sound_load_wav` (as the
floppy and hard disk sounds are read), and they are kept until 86Box
exits. Every asset path is searched for each name:

```
<asset path>/sounds/modem/
├── dial.wav
├── ringback.wav
├── busy.wav
├── ring.wav
├── dtmf/0.wav … 9.wav, a.wav, b.wav, c.wav, d.wav, star.wav, pound.wav
└── handshake/v21.wav, v22.wav, v22bis.wav, v32.wav, v32bis.wav, v34.wav, v90.wav
```

Each is 16-bit PCM WAV with the plain 44-byte header (`RIFF`, `WAVE`, a
16-byte `fmt `, then `data`) and at 48000 Hz: `sound_load_wav` reads
nothing else, and nothing is resampled, so a file at another rate plays
at the wrong speed. Mono or stereo; of stereo only the left channel is
played. There is no profiles file and no configuration key.

A file that is missing or doesn't load leaves that one sound made in
code, as before. So does a modem whose `sound_region` isn't North America
(0, the default): the recordings are North American tones. The region is
checked each time a sound starts, since the device sets it after the
speaker is made.

## What plays when

| Sound | Recording | How |
| --- | --- | --- |
| Dial tone (before the digits, and for `W` and `,`) | `dial.wav` | Looped from the start of each dial-tone step, at factor 1 |
| A tone-dialled digit | `dtmf/<digit>.wav` | Its first S11 ms (the digit's step), at factor 1; pulse dialling's clicks are still made in code |
| Ringback, after dialling | `ringback.wav` | Looped from its start, at factor 0.6, for as long as before |
| Busy tone | `busy.wav` | Looped for its 3 s, at factor 0.6 |
| The modem's own ring, while it rings the guest | `ring.wav` | From the first ring and again at the start of every 6 s (North America's ring cycle), at factor 0.6 |
| The full handshake | `handshake/<standard>.wav` | Whole, from `ATA` (or the far end's answer), at factor 0.75, with no line noise added |

The handshake is the `sound_standard`'s: 1 `v21`, 2 `v22`, 3 `v22bis`,
4 `v32`, 5 `v32bis`, 6 `v34`, 7 to 10 (K56flex, X2, V.90, V.92) `v90`;
0, automatic, picks one from the DTE rate as before. Only the full
handshake (the default) plays a recording; the simple and off settings
of `sound_handshake` (built with `ENABLE_MODEM_ADVANCED_CONFIG`) don't
change.

A factor multiplies the recording's sample (v / 32768) before the
speaker's level, as the made sounds' 0.6 always did: 11000 × 0.30, 0.30,
0.55 or 0.85 for `ATL0` to `ATL3`. The 1 % noise added while the speaker
sounds is unchanged, and `ATM0` silences everything.

## Timing

Every step of the dial, ringback and the busy tone lasts as long as
before; only what plays in it changes.

With a handshake recording, the handshake lasts the recording's length in
ms (frames × 1000 / 48000, rounded down), and carrier detect is its end:

- An answering modem's `CONNECT` comes that long after `ATA`; a dialling
  modem's that long after the far end answers (after the dial and
  ringback). For `v32bis.wav` of 266942 frames, 5561 ms. Carrier comes
  up then; an answering modem holds its output to the DTE for 250 ms
  after it, as it always has, so the `CONNECT` text reaches the guest
  that much later.
- `ATM1` and `ATM3` play the whole recording, as `ATM2` does, since
  carrier detect only comes at its end.
- The virtual ISP's calls report `CONNECT` 6 s before the end, or half
  way for a recording under 12 s, as they did before the end of the
  made handshake.

## Tests

`modem_sound_recordings_tests` writes made-up WAVs into a temporary asset
folder, two of them left out, and reads them with the real
`sound_load_wav`: the handshake's length for each standard and from the
DTE rate, the plan's length for a missing file and for the other regions
(set after the speaker is made), and sample by sample what plays for the
handshake under `ATM1` to `ATM3`, `ATM0` and `ATL3`, the ring, the dial
tone, the digits (a missing one made in code), ringback and the busy
tone. `modem_sound_tests_*` cover the sounds made in code, with no
recordings.

`tests/device/modem/char_modem_dial_smoke.py --assetpath <folder>` adds
case s: a machine at `sound_standard` 5 answers a call, `CONNECT` comes
as long after `ATA` as `handshake/v32bis.wav` lasts, and the `modem`
stream recorded meanwhile with `audio start` correlates with that file at
0.75 of `ATL2`.
