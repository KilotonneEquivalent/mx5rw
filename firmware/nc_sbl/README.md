# NC read-SBL — our own SH-2 flash loader (clean-room)

Our own Secondary Boot Loader for the Mazda MX-5 NC PCM (Renesas SH7058,
SH-2E, big-endian), built with the miatacc `sh2eb-elf` toolchain. It ships **no
Denso/romdrop bytes** — it implements the Renesas-documented SH7058 F-ZTAT
method and a host↔SBL protocol of our own design.

- Flash method (erase/program registers): [../../docs/mx5-flash-loader-anatomy.md](../../docs/mx5-flash-loader-anatomy.md)
- Entry/init/CAN comms facts: [../../docs/mx5-sbl-comms-anatomy.md](../../docs/mx5-sbl-comms-anatomy.md)
- Plan and rationale: [../../specs/016-nc-flash-loader/](../../specs/016-nc-flash-loader/spec.md)

## Read-first bring-up

The loader is brought up **read-only first** (spec 016, Milestone A). A read SBL
exercises the whole harness — toolchain, upload into RAM, entry, init, CAN, the
handshake, ISO-TP streaming — but performs **no erase and no program**, so it
cannot brick the ECU, and it validates against a perfect oracle: the byte-perfect
1 MB `23` read we already hold. Only once the read SBL streams flash back
byte-identical do we add the two F-ZTAT operations (Milestone B).

## Files

| File | Role |
|---|---|
| `start.S` | Entry stub. `_start` at **offset 0** (the PCM jumps to the first byte): set SP, mask interrupts, clear `.bss`, `jsr sbl_main`. |
| `io.h` | MMIO helpers + the SH7058 register/mailbox map (HCAN2, WDT, flash) — every address anchored to the disassembly evidence. |
| `sbl.c` | The read loader: WDT service, HCAN2 RX/TX (mailbox 14/15), ISO-TP send incl. **multi-frame TX** (the piece the write loader lacks), and the read-request dispatch that streams flash back. |
| `sbl.ld` | Linker script — everything at `0xFFFF8000`, `.text.start` first so entry == offset 0. |
| `build.sh` | Cross-build to a raw binary; asserts entry/`_start` == `0xFFFF8000`. |

## Read protocol (our own, host ↔ SBL; IDs 0x7E0→0x7E8 inherited)

- **Request** (ISO-TP Single Frame): `23 AA AA AA AA LL LL` — SID `0x23`, 32-bit
  big-endian address, 16-bit big-endian length (≤ `0xFFE`, the ISO-TP message cap).
- **Response**: `0x63` then `LL` flash bytes, as ISO-TP — a Single Frame, or a
  First-Frame + Consecutive-Frames stream (STmin/BS 0) for larger reads.
- **Error**: `7F 23 NRC` — `0x31` requestOutOfRange, `0x11` serviceNotSupported.

The host issues sequential requests across `0x00000`–`0xFFFFF` (e.g. `0x400`/`0x800`
per message) and concatenates the responses; the result is diffed byte-for-byte
against the known-good `23` read. No erase, no program — non-destructive.

## Build

miatacc is a Linux toolchain — build in WSL:

```
PATH="$HOME/x-tools/miatacc/bin:$PATH" bash firmware/nc_sbl/build.sh
# -> firmware/nc_sbl/nc_sbl.bin, with:
# PASS  entry == _start == 0xffff8000 (offset 0 of the blob)
```

Flags: `-m2e -mb -O2 -ffreestanding -fno-builtin -nostdlib -nostartfiles`, own
linker script, `objcopy -O binary`. `-lgcc` supplies the soft
multiply/divide helpers SH-2 lacks (kept off the hot path where we can). The
final redistributable blob is produced into `assets/mx5/nc_sbl.bin` by the app
build step (spec 016 T1620); the outputs here are intermediates and gitignored.

## Memory layout (on-chip RAM 0xFFFF0000–0xFFFFBFFF)

| region | use |
|---|---|
| `0xFFFF8000` | SBL load address / entry (executes from here) |
| `0xFFFF8000–0xFFFF9FFF` | SBL code/data (8 KiB window) |
| `0xFFFFA000` | initial stack pointer (grows down) |
| `0xFFFFA000–0xFFFFBFFF` | receive/work buffers |
| `0xFFFF0020` / `0xFFFF0820` | F-ZTAT program / erase routines (downloaded by the controller, Milestone B) |
