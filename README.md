# mx5rw

Read and write the ECU (PCM/ECM) of a Mazda MX-5 NC1/2/3.
It contains my own implementation of the Secondary Boot Loader.
It reads the ECU faster than any other tool.
It can set or reset the password in the ROM, and unlock an ECU whose password is not the stock one (if you know it).

![Success!](assets/complete.png)

**A failed write can brick the PCM.** Bench work first. Recovery over CAN depends
on the boot blocks, which this tool never erases.

## What it does

- read the ROM from the ECU, and write it back
- write a ROM image with a loader that checksums every block
- validate and correct ROM checksums
- show, change or reset the SecurityAccess password stored in the ROM
- unlock an ECU whose password is not the stock one, if you know it
- knows the MazdaEdit password, so an ECU locked with that one opens too

![Programming window](assets/programming.png)

## Requirements

Windows, and a J2534 adapter.

![Verify](assets/verify.png)

## Build

The 32-bit build is on purpose: most J2534 drivers are 32-bit only.
MSVC or MSYS2 GCC, and CMake, are required. The build is self-contained, so no
external libraries are needed.

```
git clone --recursive https://github.com/petrolhead-electronics/mx5rw
cmake -B build -A Win32
cmake --build build --config Release
```

- `mx5rw.exe` — the GUI, the default tool
- `mx5rw_cli.exe` — the optional terminal tool (`-DMX5RW_BUILD_CLI=ON` to build it)

## Usage

The first run shows the licence; you must accept it once.

Pick an adapter, browse for a ROM, and use the buttons.
CAN traces are written to `can_dumps\` next to the tool.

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

If, God forbid, you experience a failed write, **do not switch the ignition off**:
run `--postmortem` first.
It reads the record the loader leaves in PCM RAM, which a power cycle destroys.

## The loader

`firmware/nc_sbl` — the flash driver uploaded into PCM RAM. See
[firmware/nc_sbl/README.md](firmware/nc_sbl/README.md).

## Licence

MIT. See [LICENSE](LICENSE). Third-party components under `third_party/`, and
Dear ImGui, keep their own licences.
