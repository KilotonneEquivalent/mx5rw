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
