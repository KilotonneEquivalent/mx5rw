# Secondary Boot Loader for Mazda MX 5 NC


Flash-resident Secondary Boot Loader (SBL) for the Mazda MX5 NC ECU (Renesas SH7058 MCU)

You need GNU sh2eb-elf toolchain to actually build it, but I doubt you need.    l

This bootloader implements the Renesas-documented SH7058 F-ZTAT method.
And a host <==> SBL protocol of my own design (more logs for debug).
For more information read FLAH.md and CAN.md

## What it does

To write a NAND flash memory you first need to erase it by design.
So SBL was created exactly for this task: it is uploaded first into RAM, executea entry, init, inits CAN, 
does the handshake, erases and ISO-TP streams firmware blocks.

## Files

| File | Role |
|---|---|
| `start.S` | `_start` at **offset 0** (the CPU jumps to the first byte): set SP, mask interrupts, clear `.bss`, `jsr sbl_main` |
| `io.h` | MMIO helpers + the SH7058 register/mailbox map (HCAN2, WDT, flash) |
| `sbl.c` | The read loader: WDT service, HCAN2 RX/TX (mailbox 14/15), ISO-TP send incl. **multi-frame TX** (the piece the write loader lacks), and the read-request dispatch that streams flash back. |
| `sbl.ld` | Linker script — everything at `0xFFFF8000`, `.text.start` first so entry == offset 0. |
| `build.sh` | Cross-build to a raw binary; asserts entry/`_start` == `0xFFFF8000`. |

## CAN protocol (IDs 0x7E0/0x7E8)

### Read

### Write

The loader is uploaded by the boot ROM as the 0x1800-byte boot block (`34`,
six raw `36` frames); the erase starts on the final frame. It carries a
parameter block `{'NCSB', start, mode, 'SEQ2'}` the host patches before upload
(`start` = first erase base to flash, `mode` 0 = write, 1 = probe, 2 = erase
one block, 3 = post-mortem). Then the data stream, ISO-TP on 0x7E0/0x7E8:

| host → loader | loader → host | meaning |
|---|---|---|
| `36 <bsc> <sum32> <1024 bytes>` | `76 <bsc>` | programmed (8 × 128-byte units, each read back) — bsc starts at 1, wraps `FF → 00`; `sum32` = 32-bit sum of the block's big-endian words |
| `36 <bsc> …` with `bsc == last` | `76 <last>` | a replay of the last block: acknowledged, **not** programmed again |
| `36 <bsc> …` with any other bsc | `7F 36 73 <expected as a word>` | stream out of step: nothing programmed, loader keeps listening; the host aborts |
| `36 <bsc> <sum32> …` with `sum32` ≠ sum of the data | `7F 36 74 <sum the loader computed>` | stale payload under a fresh counter: nothing programmed, loader keeps listening; the host re-sends (bounded, 4 sends) |
| `36 …` (flash failed) | `7F 36 <nrc> <word>` | `<word>` = FPFR / init status; `67` = CPU exception (vector + PC); `68` = read-back mismatch (`<word>` = flash address); loader parks |
| `37` | `77` | pointer reached end of flash: reset into the new firmware |
| `37` early | `7F 37 79` | stream did not cover the region; loader parks |
| `22 <idx>` | `62 <idx> <word>` | black-box record word (parked loader, or mode 3) — see docs/postmortem.md |

`'SEQ2'` is how the host knows to send the counter and the checksum; a blob
without it (the stock Denso loader, the boot ROM) gets the raw `36 <data>`
stream, where a block is never re-sent. (`'SEQ1'`, the counter alone, was
never shipped: on the bench the counter arrived fresh over the previous
block's data, which only a checksum can catch.)

## Build

see BUILDING.md for information

## Memory layout (on-chip RAM 0xFFFF0000–0xFFFFBFFF)

| region | use |
|---|---|
| `0xFFFF8000` | SBL load address / entry (executes from here) |
| `0xFFFF8000–0xFFFF9FFF` | SBL code/data (8 KiB window) |
| `0xFFFFA000` | initial stack pointer (grows down) |
| `0xFFFFA000–0xFFFFBFFF` | receive/work buffers |
| `0xFFFF0020` / `0xFFFF0820` | F-ZTAT program / erase routines |
