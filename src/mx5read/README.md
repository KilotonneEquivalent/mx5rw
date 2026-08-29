# mx5read — unlock an NC PCM and read its ROM

A tiny standalone tool that connects to a Mazda NC (Denso SH7058) PCM over J2534,
unlocks it, and downloads the full 1 MB ROM to a file.

**Legitimate use only.** This is an access/interoperability tool for an ECU you
own. It reads only — it never writes the ECU.

## Usage

```
mx5read                       # connect, unlock, download the ROM (auto-named file)
mx5read myrom.bin             # same, to a file you name
mx5read myrom.bin --device 1  # pick the adapter (skip the prompt)
mx5read --key EpSMZ           # use your own secret instead of the two known ones
```

Options:

- `--device N` — adapter index (default: prompt, or the only one found).
- `--key SECRET` — substitute the built-in salts with a single secret you supply.
- `--session HH|none` — session byte to enter before unlock (default `85`).

## How the unlock works

The NC PCM gates ROM reads behind a 24-bit seed→key exchange (`27 01` → seed,
`27 02 <key>`). The key is derived from the seed by a fixed algorithm keyed on a
small secret ("salt"). Two salts are known and tried in order:

- `MazdA` — stock Mazda.
- `EpSMZ` — MazdaEdit/Epifan-locked ECUs.

The moment one unlocks, the ROM download begins. If a shop re-locked the ECU with
a different secret, pass it with `--key SECRET`.

The ECU locks out after a few wrong keys per power-cycle, so the tool stops on the
first `7F 27 36/37` (exit code 3) — power-cycle and retry.

## Read speed

The read uses fixed **0x400** blocks over `ReadMemoryByAddress` (0x23). The NC PCM
rejects larger lengths (`NRC 0x31`), so there is no bigger block to ask for. A full
1 MB read takes ~3–4 minutes.

That floor is the ECU's **per-block response time** (~0.2 s/block), not the link:
setting the ISO-TP flow-control STmin/BlockSize to 0 was measured to change nothing
(226 s either way on an SM2). This matches nc-flash and romdrop, which read the same
way. The only materially faster path is an in-ECU **streaming loader** (one upload,
then a continuous dump — far fewer round-trips), which this tool does not do.
