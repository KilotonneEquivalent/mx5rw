# nc_sbl

Clean-room secondary boot loader for the Mazda NC PCM (Renesas SH7058). Uploaded
into on-chip RAM at `0xFFFF8000` by the stock download service; it then erases and
programs the flash, or reads it back. Ships no Denso bytes.

Reading through the loader takes 38 s for 1 MiB against 213 s through the ECU's own
handler, and touches nothing: no FWE, no erase.

Full reference — protocol, registers, black box, invariants: **[SBL.md](SBL.md)**.

## Build

```
PATH="$HOME/x-tools/miatacc/bin:$PATH" bash build.sh
bash simcheck.sh
```

Needs the `sh2eb-elf-` toolchain. Produces `nc_sbl.bin`; copy it to
`assets/nc_sbl.bin` to embed it in the host tool.

No toolchain yet? [BUILDING.md](BUILDING.md) has the WSL recipe for miatacc
(binutils 2.45 + GCC 15.2.0 for `sh2eb-elf`) and for the simulator
`simcheck.sh` wants.

The build fails if the entry is not at offset 0, or if the image reaches
`0x1540` — the host places the `*SBL_END` marker there.

## Rules

- never erase EB0/EB1 (`0x0000`–`0x1FFF`): they are the CAN recovery path
- never re-send a `36` block on the raw stream (no counter — it gets applied twice)
- feed the external supervisor (port `F738` bit 15) or the chip is reset from
  outside ~1.5 s later
- never power-cycle a failed write before reading the black box

The rest, and why, is in [SBL.md](SBL.md).
