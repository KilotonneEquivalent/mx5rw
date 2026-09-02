# mx5rw

Read and write the ECU of a Mazda MX-5 NC (Denso PCM, Renesas SH7058), for a car
you own.

**A failed write can brick the PCM.** Bench work first. Recovery over CAN depends
on the boot blocks, which this tool never erases.

## What it does

- read the 1 MB ROM off the ECU, verified against the ROM's own checksum table
- write a ROM image with a clean-room loader that checksums every block
- validate and correct ROM checksums
- show, change or reset the SecurityAccess password stored in the ROM
- unlock an ECU whose password is not the stock one

## Requirements

Windows, and a J2534 adapter. The J2534 vendor DLLs are 32-bit, so build 32-bit.

## Build

```
git clone --recursive https://github.com/petrolhead-electronics/mx5rw
cmake -B build -A Win32
cmake --build build --config Release
```

Dear ImGui is fetched at configure time. Everything is statically linked: the
executables need no runtime redistributable.

Two binaries land in `build/Release`:

- `mx5rw.exe` — the GUI, the default tool
- `mx5rw_cli.exe` — the optional terminal tool (`-DMX5RW_BUILD_CLI=OFF` to skip it)

## GUI

English and Russian out of the box; a language is one `lang/*.lang` file, baked
in at build time. The first run shows the licence, which must be accepted once.

Pick an adapter, browse for a ROM, and use the buttons. The log pane shows every
block written with its checksum; select and copy from it, or read the same text
from `mx5rw.log` beside the executable. CAN traces are written to `can_dumps\` next to it.

Writing needs the confirmation checkbox ticked. "Read back and verify after
writing" is on by default and compares the ECU against the image byte for byte.

## CLI

```
mx5rw_cli read [out.bin] [--device N] [--key SECRET]
mx5rw_cli write --image rom.bin [--diff current.bin] --write
mx5rw_cli write --image rom.bin --postmortem
mx5rw_cli show-key  --image rom.bin
mx5rw_cli set-key   --image rom.bin [--salt S | --lfsr H] --out new.bin
mx5rw_cli reset-key --image rom.bin --out new.bin
```

`read` and `write` write a transcript to `mx5rw-<cmd>-<stamp>.log`.

After a failed write, **do not switch the ignition off**: run `--postmortem`
first. It reads the record the loader leaves in PCM RAM, which a power cycle
destroys.

## The loader

`firmware/nc_sbl` — the flash driver uploaded into PCM RAM. See
[firmware/nc_sbl/README.md](firmware/nc_sbl/README.md).

## Licence

Free for any noncommercial purpose under the PolyForm Noncommercial License
1.0.0. Commercial use requires a separate licence: contact ookami@mail.ru.
See [LICENSE](LICENSE).
