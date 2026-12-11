# CAT vendor commands (`0x7E`)

The radio presents itself to CAT programs as an Icom IC-705 (CI-V address
`A4`; the controller is `E0`). Some of what the radio has cannot be reached
with Icom's commands, or only in a form that loses what the radio has. Those
get commands of their own under **`0x7E`**, with numbered subcommands:

- Icom does not use `0x7E` for the IC-705, and the firmware answered NG to it,
  so no existing client sends it: nothing changes for anyone.
- No existing Icom command changes behaviour.
- `7E` with no subcommand, or an unknown one, answers NG (`FA`).

They work the same over the serial/USB CAT and the network CAT.

Frames are written as hex bytes, `FE FE` preamble and `FD` end included.
`FB` = OK, `FA` = NG. Two-byte values are **4 BCD digits, most significant
first** (e.g. 1500 → `15 00`).

| Subcommand | What | Read | Write |
|---|---|---|---|
| `7E 01` | RX filter edges in Hz | yes | yes |
| `7E 02` | Notch (DNF): on, AUTO, centre, width | yes | yes |
| `7E 03` | Station identity (callsign, locator, town, name) | yes | no |
| `7E 04` | TX meter: power, SWR, ALC | yes | no |
| `7E 05` | Radio busy (an app is open on the radio) | yes | no |
| `7E 06` | ATU state: on, tuning memory for this frequency | yes | no |

Code: `src/cat/civ_processor.cpp`, `handle_vendor_x7e()`. Tests:
`tests/test_civ.cpp`.

A client can send a `7E` read once after connecting: firmware without the
command answers NG, and the client can then turn the feature off.

---

## `7E 01`: RX filter edges

The radio's RX filter is two edges in audio Hz, as the filter panel shows
them. `1A 03` reads only the width, as an Icom code (symmetric, in 50/100/200
Hz steps), from which the edges cannot be told, and cannot set it.

```
read:   FE FE A4 E0 7E 01 FD              ->  FE FE E0 A4 7E 01 LL LL HH HH FD
write:  FE FE A4 E0 7E 01 LL LL HH HH FD  ->  FB, or FA
```

- `LL LL` low edge, `HH HH` high edge, 0000–6000. Example, USB 50–2950 Hz:
  `7E 01 00 50 29 50`.
- NG when the payload is not 4 bytes, a nibble is not a decimal digit,
  `low >= high`, `high > 6000`, or in CW/CW-R `high` is not above the key
  tone.
- A write sets the same parameters as the filter panel, so the mode's rules
  are the radio's:

  | Mode | Effect of a write |
  |---|---|
  | USB, LSB, USB-D, LSB-D | low and high as given |
  | AM, NFM | low stays 0; only high is set (send e.g. `00 00` as low) |
  | CW, CW-R | only the high edge is used: centred on the key tone, width = 2 × (high − key tone); above 2 × key tone, low 0 and high as given. NG when high is not above the key tone |

  Values the mode does not allow are clipped and answered `FB`: read the edges
  back after a write.
- Each mode has its own filter: a write changes the current mode's.

## `7E 02`: notch (DNF)

`16 41` / `16 48` answer NG, and nothing set the notch's frequency or width.

```
read:   FE FE A4 E0 7E 02 FD                    ->  FE FE E0 A4 7E 02 ON AU CC CC WW WW FD
write:  FE FE A4 E0 7E 02 ON AU CC CC WW WW FD  ->  FB, or FA
```

| Field | Contents |
|---|---|
| `ON` | notch on: `00` / `01` |
| `AU` | AUTO: `00` / `01` |
| `CC CC` | centre, 100–3000 Hz |
| `WW WW` | width, 10–100 Hz |

- The radio's own parameters, global (not per mode). A write always carries
  all four: send back the ones you do not change, as read. They are written
  centre and width first, then AUTO, then ON.
- Multiples of the encoder steps (50 Hz, 5 Hz) are not required.
- NG when the payload is not 6 bytes, `ON` or `AU` is not `00`/`01`, a nibble
  is not a decimal digit, or centre or width is out of range.
- Example, notch on at 1500 Hz, width 30 Hz: `7E 02 01 00 15 00 00 30`.

## `7E 03`: station identity (read only)

For a client's macros (my call, locator, town, name): one source, set on the
radio.

```
read:   FE FE A4 E0 7E 03 NN FD  ->  FE FE E0 A4 7E 03 NN <text> FD
```

| `NN` | Setting |
|---|---|
| `00` | callsign |
| `01` | locator (`qth`) |
| `02` | operator's town (`op_qth`) |
| `03` | operator's name (`op_name`) |

- `<text>`: the stored string as UTF-8, no terminator, no padding; its length
  is implied by the `FD`. An empty setting answers no text bytes (not an
  error).
- At most 32 bytes, cut without splitting a UTF-8 character.
- `FD`, `FE`, `FF` and control bytes (`< 0x20`, `0x7F`) are sent as `?`.
- One field per request: the CI-V answer buffer is 64 bytes.
- NG with no `NN`, `NN` above `03`, or any byte after `NN` (the identity is
  changed on the radio only).

## `7E 04`: TX meter (read only)

`15 11` (power) answers no data and overflows above about 8 W; `15 12` (SWR)
reads very high at SWR 1.0. They are left as they are.

```
read:   FE FE A4 E0 7E 04 FD  ->  FE FE E0 A4 7E 04 TX PP PP SS SS AA AA FD
```

| Field | Contents |
|---|---|
| `TX` | `01` in TX, `00` in RX |
| `PP PP` | power in tenths of a watt (5.0 W → `00 50`), 0000–9999 |
| `SS SS` | SWR in hundredths (1.35 → `01 35`), 0000–9999 |
| `AA AA` | ALC in tenths, as the radio shows it (2.5 → `00 25`), 0000–0100 |

- The last values from the BASE as they came: **not** smoothed, and the SWR
  **not** cut at 5 as on the display. Smoothing and peak hold are the
  client's job.
- In RX: `TX = 00` and the last values of the previous TX. Before any TX: all
  zero.
- NG with any byte after `04`.

## `7E 05`: radio busy (read only)

An app open on the radio (FT8, WeFax, SSTV...) sets mode, filter and
frequency for itself and holds them. A client that changes them fights the
app; with this, it can pause until the radio is free.

```
read:   FE FE A4 E0 7E 05 FD  ->  FE FE E0 A4 7E 05 BB FD
```

- `BB`: `00` free, `01` busy.
- **Busy:** any window running (every app of the APP pages, Settings, QTH,
  Callsign, the frequency entry...), and the RTTY app. Windows opened inside
  an app belong to it.
- **Free:** the main screen with any of its button pages and its short
  messages (the text that shows for a moment). The CW and voice message
  windows (MSG key) are windows: busy.
- The answer may lag the screen by up to 200 ms; once a second is enough.
- Nothing else changes while busy: the radio refuses no command.
- NG with any byte after `05`.

## `7E 06`: ATU state (read only)

What the radio's ATU label shows. Switch the ATU on and off with the Icom
command `1C 01` (`00` off, `01` on; only in RX).

```
read:   FE FE A4 E0 7E 06 FD  ->  FE FE E0 A4 7E 06 EN MM FD
```

| Field | Contents |
|---|---|
| `EN` | `01` ATU on, `00` off |
| `MM` | `01` a tuning memory is loaded for the current antenna and frequency, `00` none. Always `00` while the ATU is off. |

- `01 01`: label white; `01 00`: orange (on, no memory yet); `00 00`: off. The
  label greyed out by a transverter is not reported.
- NG with any byte after `06`.

---

## Adding a subcommand

Take the next free number, keep NG for anything malformed, never change an
existing subcommand's answer (add a new one instead), add tests to
`tests/test_civ.cpp` and a section here.
