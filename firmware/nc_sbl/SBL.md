# NC write-SBL — reference

Secondary boot loader. Mazda NC PCM. Renesas SH7058 / SH-2E, big-endian.

Uploaded into on-chip RAM at `0xFFFF8000` by the stock `34`/`36` download. 
PCM jumps to offset 0 after the 6th upload frame. 
From there this code owns the flash.

DESTRUCTIVE. A wrong parameter bricks an ECU.

---

## 1. Rules

Break one and you lose an ECU or the evidence.

| # | Rule |
|---|---|
| R1 | Never erase EB0/EB1 (`0x0000`–`0x1FFF`). They hold the boot ROM path. Erased = no CAN recovery. |
| R2 | Never re-send a `36` block on the RAW stream (boot ROM, stock Denso loader). No counter there. The loader applies it twice at the next address. |
| R3 | Re-send only on the SEQ2 stream, only after `76 <previous bsc>` or `7F 36 74`. Both mean nothing was programmed. |
| R4 | Feed the external supervisor. See §7. Stop feeding = external reset ~1.5 s later, no trace. |
| R5 | Never power-cycle a failed write before the post-mortem reads the black box. RAM is the only witness. |
| R6 | Never CN400 boot-mode erase to "clean up". It erases EB0/EB1 and the evidence. |
| R7 | Erase start must be a real block base. Misaligned start erases blocks the host will not rewrite. |
| R8 | A partial write never reboots. Halt instead. |

---

## 2. Memory organization

| Address | Contents |
|---|---|
| `0x000000`–`0x0FFFFF` | on-chip flash, 1 MiB, memory-mapped |
| `0x000000`–`0x001FFF` | EB0/EB1 boot blocks. Never erased. |
| `0x002000`–`0x0FFFFF` | calibration + code. The write region. |
| `0x0FF650` | ROM checksum table `{start, end_inclusive, checksum}` be32 |
| `0x0FFB00`–`0x0FFB7F` | flash counter / `_WDS`. Erased, never programmed. |
| `0xFFFF0000` | F-ZTAT program routine, downloaded |
| `0xFFFF0800` | F-ZTAT erase routine, downloaded |
| `0xFFFF8000` | loader image, entry at offset 0 |

Black box copies live outside the loader image, its stack, and `0xFFFF0000`–`0xFFFF0FFF`.
Primary `0xFFFF7FC0`, mirror `0xFFFF1FC0`. Boot ROM download state is at
`0xFFFFBFB0`–`0xFFFFBFC4`; its stack grows down from `0xFFFFBFA0`.

## 3. Registers

Addresses are fact, from the captured-loader disassembly. Names are inference.

HCAN2. Config inherited from the boot ROM. No controller init. MB14 = RX, MB15 = TX.
IDs `0x7E0` → `0x7E8`, inherited, never set.

| Name | Address | Note |
|---|---|---|
| RXPR | `0xFFFFD042` | RX pending, bit `0x4000` = MB14 |
| UMSR | `0xFFFFD05A` | overrun, bit `0x4000` = MB14 |
| TXPR | `0xFFFFD022` | TX request, bit `0x8000` = MB15. Hardware clears during arbitration. |
| TXACK | `0xFFFFD032` | TX ack, w1c. Only this proves the frame went out. |
| MB14 DLC | `0xFFFFD2C5` | low nibble |
| MB14 data | `0xFFFFD2C8` | 8 bytes |
| MB15 data | `0xFFFFD2E8` | 8 bytes |

WDT. TCSR reads as a byte at `EC10`. TCSR and TCNT both write as words to `EC10`:
key `A5` = TCSR, key `5A` = TCNT. RSTCSR reads at `EC13`, writes keyed word at `EC12`
(`5A` = config, `A5` = flags).

| Name | Address |
|---|---|
| TCSR read | `0xFFFFEC10` |
| TCSR/TCNT write | `0xFFFFEC10` |
| RSTCSR write | `0xFFFFEC12` |
| RSTCSR read | `0xFFFFEC13` |

TCSR bits: OVF `0x80`, WT/IT `0x40` (1 = watchdog/reset mode), TME `0x20`,
reserved-ones `0x18`, CKS mask `0x07`. CKS 4 = phi/512 = 3.28 ms overflow at 40 MHz.
CKS 7 = phi/8192 = 52.4 ms.

F-ZTAT flash controller.

| Name | Address | Note |
|---|---|---|
| FCCS | `0xFFFFE800` | FWE `0x80`, FLER `0x10`, SCO `0x01` |
| FPCS | `0xFFFFE801` | 1 = download program routine |
| FECS | `0xFFFFE802` | 1 = download erase routine |
| FKEY | `0xFFFFE804` | `0xA5` = download, `0x5A` = execute, `0x00` = locked |
| FTDAR | `0xFFFFE806` | destination select. Bit 7 = TDER, download refused. |

`FPEFEQ` = `0x0FA0` (40.00 MHz, 0.01 MHz units).

Other.

| Name | Address | Note |
|---|---|---|
| heartbeat port | `0xFFFFF738` | bit 15. See §7. |
| FWE gate PDIOR | `0xFFFFF740` | bit `0x0100` (PD8), direction |
| FWE gate PDDR | `0xFFFFF746` | bit `0x0100` (PD8), data. Write data before direction. |
| BSC | `0xFFFFEC00` / `EC04` / `EC08` | entry values `0x00000000` / `0x00001FFF` / `0x00E8` |

BSC writes are what the working Denso loader does at entry before touching flash.
Skipping them was a candidate cause of `flash_init` returning `0x72` on the car.

---

## 4. Upload

Boot block is `0x1800` bytes: `34` then six raw `36` frames. Erase starts on the
final frame. Pad with `0xFF`, not `0x00` — `0x00` padding fails the erase.

The PCM's own `36` handler scans each incoming block for the 8-byte ASCII marker
kept at ROM `0x1F68` (`*SBL_END` on NC1). Rules the handler enforces:

- marker must appear in the LAST upload block;
- marker must appear NOWHERE earlier.

A marker seen while blocks remain is refused, exactly as a missing one is. So the
marker cannot be built into the loader image (that lands in an early block). The HOST
places it at upload offset `0x1540`. This is why the loader must be smaller than
`0x1540` = 5440 bytes.

Every upload before this was discovered got `7F 36 72`.

## 5. Parameter block

Four be32 words in the image, found by magic, not by offset.

| word | value |
|---|---|
| 0 | `'NCSB'` = `0x4E435342` |
| 1 | start address. Host-patched. |
| 2 | mode. Host-patched. |
| 3 | `'SEQ2'` = `0x53455132`. Not patched. |

Word 3 tells the host which wire format the loader speaks. A blob without it gets the
raw `36 <data>` stream. `'SEQ1'` (counter, no checksum) was never shipped.

The `volatile` on the parameter array matters: without it the compiler constant-folds
the initialiser and the patched value is ignored.

### Modes

| mode | name | flash touched |
|---|---|---|
| 0 | full write | erase from `start` to end, then program |
| 1 | probe | none erased. Programs a short run at `start`. |
| 2 | erase only | erase from `start` up, then stop |
| 3 | post-mortem | none. No FWE, no download. |
| 4 | read | none. No FWE, no download. Serves flash back over CAN. |

Mode 1 works because NOR programming only clears 1 → 0: an already-erased region takes
a program with no erase. It exercises session, security, `34`, upload, `36`, F-ZTAT
program and `37` with the calibration never at risk. Host must point it at a genuinely
erased region outside every checksum range.

Mode 2 proves the erase path on hardware: the read-back shows `0xFF`. Erase-then-restore
cannot prove that — programming original bytes over a FAILED erase reads identical.
Destructive: checksums are invalid until reflashed.

Mode 3 reads the previous run's black box before the operator does anything else.

Start validation: modes 0 and 2 require an exact erase-block base. Mode 1 requires
`start >= 0x2000`, `< 0x100000`, and `128`-byte aligned. Bad start = `7F 36 75`.
Bad mode = `7F 36 66`.

---

## 6. Wire protocol

ISO-TP on `0x7E0` → `0x7E8`. Every response is a single frame, 1–7 bytes, except the
read service (§6.4), which segments. Flow control sent on a First Frame is `30 00 00`
(ClearToSend, BS 0, STmin 0); when the loader is the sender it waits for the host's
Flow Control, honours BS, and ignores STmin — `can_tx` already paces at the bus rate.

### Erase phase

One `7F 36 78` before each erase block, confirmed on the bus (TXACK) before the
routine may change flash. If the mailbox is stuck, halt with FWE low. The final `76`
is the response the host is still holding for the last upload frame.

Differential start = fewer blocks = fewer `78`s. Host tolerates up to the full count.
Probe mode sends no `78`.

### Data stream (SEQ2)

`36 <bsc> <sum32> <data>`, data `0x400` bytes, multi-frame. No address: the loader
keeps a running destination pointer, `start` + `0x80` per programmed unit.

`bsc` starts at 1, wraps `0xFF` → `0x00`. `sum32` = plain 32-bit sum of the block's
big-endian words.

| loader sees | answer | programmed | pointer |
|---|---|---|---|
| `bsc == last` | `76 <bsc>` | no | unchanged |
| `bsc == last+1`, sum OK | `76 <bsc>` after program + read-back | yes | advances |
| `bsc == last+1`, sum bad | `7F 36 74 <sum computed here>` | no | unchanged |
| any other bsc | `7F 36 73 <expected>` | no | unchanged |
| flash failure | `7F 36 <nrc> <word>` then halt | partial | — |

Host re-sends on `76 <last>` and on `74`. Safe by construction: a block the loader HAS
programmed is acknowledged, never applied twice. Host gives up after 4 sends.

`74` carries the sum of what actually arrived, so the host can recognise it as the
previous block's data and say so.

### Exit

`37` → `77` when complete. Complete means: mode 0, pointer reached `0x100000`;
mode 1, pointer moved at all; mode 2, the erase loop finished.

Incomplete → `7F 37 79`, then halt. A partial write must not reboot (R8).

After a successful `77`: mode 0 waits for TXACK, arms the WDT in reset mode
(52 ms), stops kicking, and the PCM boots the new firmware. Mode 2 sends `77`,
waits for TXACK, then parks — the erased image is intentionally not bootable.

### Read service (mode 4)

```
23 <a3 a2 a1 a0> <l1 l0>   ->  63 <data>     multi-frame, len 1..0xFF0
37                          ->  77, then a watchdog reset into the firmware
anything else               ->  7F <sid> 11
```

Same request shape as the stock ReadMemoryByAddress, so the host reads it with the
code it already had. `23` with a bad length or a span past `0x100000` answers
`7F 23 31`; a short request answers `7F 23 13`.

Why it exists. The stock handler is slow, measured on the bench (read trace,
2026-09-03 07:22, 1024 blocks):

| | |
|---|---|
| `23` request → `7F 23 78` (busy) | 42 ms |
| busy → `63` data delivered | 166 ms |
| of which bus time for 1 KB | ~40 ms |
| per 1 KB block, total | 208 ms |

So ~168 ms of every block is the ECU thinking. It also refuses anything above
`0x400` with `7F 23 31`, making a full read 1024 round trips: **213 s**.

Flash is memory-mapped at 0, so in here a block is a copy and the bus is the only
cost left. Measured after the change: **38.1 s for 1 MiB, 26.8 KiB/s** — 5.6x, and
close enough to the ~40 s of pure ISO-TP bus time that the read is now bus-limited.
Reading is faster than writing.

Nothing is written: no FWE, no routine download, no erase, no program. A failure
leaves the loader in RAM, which a power cycle clears — so unlike a write, an
attempt costs nothing.

### Post-mortem service

Served in mode 3, and after every `halt()` with the live record.

| request | answer |
|---|---|
| `22 <idx>` | `62 <idx> <word be32>`, idx 0..11 |
| `22 <idx>` out of range | `7F 22 31` |
| `37` (mode 3) | `77`, then WDT reset back into the boot ROM |
| `37` (parked live) | `7F 37 79` |
| anything else | `7F <sid> 11` |

In mode 3 the loader answers the final upload frame with `76` immediately, then serves.
A parked live loader sends no `76` — it is already behind the negative response it gave.

### NRC list

| NRC | meaning | trailing word |
|---|---|---|
| `31` | post-mortem index out of range | — |
| `61` | FTDAR.TDER set, chip refuses download | init R0 |
| `62` | DPFR seed did not stick, destination not writable RAM | init R0 |
| `63` | FWE never reflected high | op status |
| `64` | FCCS.FLER set | op status |
| `65` | erase returned OK but block is not blank | op status |
| `66` | patched mode not 0..3 | — |
| `67` | fatal CPU exception | `<vec> <pc23..0>` |
| `68` | programmed unit does not read back as sent | flash address of first mismatch |
| `71` | program routine download: DPFR non-zero | init R0 |
| `72` | program routine init refused / generic programming failure | init R0 or FPFR |
| `73` | erase routine download: DPFR non-zero, or wrong bsc | init R0 / expected bsc |
| `74` | erase routine init refused, or block checksum mismatch | init R0 / computed sum |
| `75` | patched start not usable | — |
| `78` | busy, erase in progress | — |
| `79` | transfer not complete | — |

`73` and `74` are overloaded: `flash_init` step codes vs stream errors. They cannot
collide in practice — init failures happen before any `36` data block, and both carry
a 4-byte word so the host reads them positionally. The exception PC's top byte is
dropped on the wire (RAM is `0xFFFFxxxx`, flash `0x000xxxxx`); the host restores it.

---

## 7. Watchdog and the external supervisor

The on-chip WDT is not what keeps this PCM alive.

The boot ROM (`0x0708`, `0x04C4`, `0x11F4`) and the Denso loader (`0xFFFF8388`) run the
WDT as a free-running 3.28 ms INTERVAL timer (`A5 3C`: WT/IT 0, TME 1, CKS 4, RSTE 0)
and use its overflow as a clock. On every OVF they clear the flag and XOR bit 15 of
port `F738`. That pin feeds an external supervisor.

Stop toggling it and the supervisor resets the chip from outside about 1.5 s later.
No WOVF. No exception. Nothing in the black box.

That is how the first two destructive writes of 2026-09-02 died, ~460 user-branch
callbacks into the erase of block `0x2000`.

Loader rules:

- never write TCNT — resetting it stops OVF ever arriving and silences the heartbeat;
- clear OVF only, then toggle the pin, then count the tick;
- the F-ZTAT routines call this via the user branch (FUBRA) often enough for Denso, so
  they do for us;
- reset mode is armed only when a reset is wanted (`reset_into_new_firmware`).

`RSTCSR.WOVF` is not the witness the hardware manual makes it sound like. The start-up
code shared by boot ROM and application re-initialises the WDT and clears WOVF, so a
mode-3 upload always reads `RSTCSR 0x1F` whatever reset came before. Meaningful only
if ever set.

Black box word 8 counts ticks: run time in 3.28 ms units.

## 8. Entry and exceptions

`_start` must be at offset 0 of the raw binary; the linker script puts `.text.start`
first and build.sh fails if the entry drifts. It sets its own stack pointer
(`__stack_top`, `0xFFFFA000`, grows down) rather than inheriting the boot ROM's, masks
all interrupts (SR I3–0 = 1111), zeroes `.bss`, and calls `sbl_main`. Delayed-branch
slots are used deliberately. `sbl_main` never returns; the stub spins if it does.

RAM vector table installed at entry and again after each F-ZTAT download (the download
itself needs VBR = 0). A fault during erase must not fetch its handler from the flash
being erased (HM §23.8.2). With VBR = 0 every exception vectors through the boot ROM's
table — in the flash being erased.

256 entries pointing at 65 stubs of 8 bytes. Stubs 0..63 are per-vector; stub 64 is
shared by vectors 64..255. Table lives in `.bss`, costs no image bytes. 256 unique
stubs would spend 2 KiB of a 5440-byte budget naming interrupts that cannot fire.

A stub pushes PR and calls `_vec_common`. The return address left in PR identifies the
stub, so:

```
vector = (PR - (_vec_stubs + 6)) / 8      (64 means "some interrupt")
```

`_vec_common` saves the caller-saved registers, calls `sbl_exception(vector, stacked PC)`,
and RTEs if it returns.

Fatal = vector 4..63 except 11. Those are CPU exceptions and TRAPA: re-executing the
faulting instruction only faults again. Record, report `7F 36 67`, halt.

NMI (11) and interrupts (64+) return. SR masks every interrupt at level 15, so anything
arriving is spurious. Counted, not fatal.

A recorded PC below `0x100000` means code was fetched from the array being erased.
A PC inside the loader image is an offset to look up in the ELF with objdump.

## 9. Flash driver

F-ZTAT download API. We author none of the on-chip code; we drive its documented
download-and-call contract. SH ABI: R4 = arg1, R5 = arg2, R0 = return.

Routine layout, relative to `0xFFFF0000` (program) and `0xFFFF0800` (erase):

| offset | meaning |
|---|---|
| +0x00 | DPFR, download status. 0 = OK. |
| +0x10 | execute entry |
| +0x20 | init entry, `(FPEFEQ, wdt_callback)` |

Download sequence, per routine:

1. `FPCS = 1` (program) or `FECS = 1` (erase);
2. `FTDAR = 0` (program) or `1` (erase); read back, bit 7 set = refuse, `0x61`;
3. `FKEY = 0xA5`;
4. VBR = 0;
5. seed DPFR: write `0xFF` at base; read back, must stick, else `0x62`;
6. `FCCS = SCO`, four NOPs;
7. `FKEY = 0`;
8. reinstall the RAM vector table;
9. DPFR must be 0, else `0x71`/`0x73`;
10. call init at base+0x20 with `FPEFEQ` and the FUBRA callback; non-zero → `0x72`/`0x74`,
    and its R0 is kept for the wire.

FWE is raised before download and stays high through execution. There is no documented
low→high re-entry between init and execute. `flash_shutdown()` (FKEY = 0, then FWE low)
runs on every terminal path.

Execute:

- erase: `R4` = FEBS selector. Not an address.
- program: `R4` = source (128 bytes), `R5` = destination (128-byte aligned).

FPFR bits (HM §23.4.3), returned in R0:

| bit | name | meaning |
|---|---|---|
| 6 | MD | FWE low or FLER set at call time |
| 5 | EE | block/unit could not be erased/programmed |
| 4 | FK | FKEY was not `0x5A` |
| 3 | EB | bad block number (erase) |
| 2 | WD | data source lies in flash (program) |
| 1 | WA | destination not 128-aligned or not flash (program) |
| 0 | SF | summary fail |

FPFR = 0 says the routine ran. It does not say the flash holds the bytes. So:

- after erase, read the exact mapped span and require all `0xFF` (`0x65`), then re-read
  FLER — a forbidden access can latch it and an all-ones bus value would masquerade as
  a blank block;
- after program, read the unit back and compare with the source (`0x68`, trailing word
  = address of the first mismatching byte).

Both reads happen only after the routine has returned and FKEY is 0, when user-MAT
reads are ordinary reads. Reading during the routine sets FLER.

`0xFFB00`–`0xFFB7F` is skipped by the program loop, exactly as the Denso loader does:
erased with its block, left `0xFF` for the ECU to re-stamp. The destination pointer
still advances, so the stream stays aligned. It is exactly one unit and unit-aligned
relative to the `0x2000` stream start.

### Erase blocks

The routine takes the EB number, not an address.

| base | FEBS | | base | FEBS |
|---|---|---|---|---|
| `0x002000` | 2 | | `0x020000` | 9 |
| `0x003000` | 3 | | `0x040000` | 10 |
| `0x004000` | 4 | | `0x060000` | 11 |
| `0x005000` | 5 | | `0x080000` | 12 |
| `0x006000` | 6 | | `0x0A0000` | 13 |
| `0x007000` | 7 | | `0x0C0000` | 14 |
| `0x008000` | 8 | | `0x0E0000` | 15 |

EB0 (`0x0000`, FEBS 0) and EB1 (`0x1000`, FEBS 1) are absent by design (R1).

A block's end is the next base, or `0x100000`. A non-monotonic map is rejected rather
than guessed — never guess a destructive span.

---

## 10. Black box

Kept in on-chip RAM. An SH7058 internal reset does not clear RAM. Two copies, because
the boot ROM's RAM use between crash and re-upload is only partly known. Whichever
validates is reported.

Record, be32 words:

| word | field |
|---|---|
| 0 | magic `'NCBB'` = `0x4E434242` |
| 1 | phase, last reached |
| 2 | address: erase block base or program destination of that phase |
| 3 | FUBRA count: times the F-ZTAT routine called back |
| 4 | last vector, `0xFFFFFFFF` = none |
| 5 | exception count |
| 6 | exception PC |
| 7 | last FPFR |
| 8 | heartbeat ticks (3.28 ms each) |
| 9 | checksum: `xor(words 0..8) ^ 0xA5A5A5A5` |
| 10 | entry snapshot: `RSTCSR<<24 \| TCSR<<16 \| FCCS<<8 \| FTDAR` |
| 11 | source: 0 none, 1 primary, 2 mirror, 3 live |

Words 10 and 11 are served, not stored — their indices move with the record length.

Phases:

| code | phase |
|---|---|
| `01` | sbl_main entered |
| `02` | BSC written, WDT running as heartbeat clock |
| `03` | RAM vector table installed |
| `04` | flash_init entered |
| `05` | FCCS.FWE reflected the gate |
| `06` | program routine downloaded |
| `07` | program routine init accepted |
| `08` | erase routine downloaded |
| `09` | erase routine init accepted |
| `0A` | flash_init returned 0 |
| `10` | `7F 36 78` confirmed on the bus; addr = block |
| `11` | FWE re-checked before erase |
| `12` | inside the on-chip erase routine |
| `13` | erase routine returned; FPFR = R0 |
| `14` | block read back blank |
| `15` | all blocks erased, `76` sent |
| `20` | inside the on-chip program routine; addr = destination |
| `21` | program routine returned; FPFR = R0 |
| `30` | negative response sent, halted |
| `31` | `77` sent |
| `EE` | fatal CPU exception |

Host decodes these numbers. Renumbering breaks the tool.

FUBRA count 0 means the on-chip routine never called back. A count that repeats across
runs independently of what the loader does is a time, not progress.

---

## 11. Build

```
PATH="$HOME/x-tools/miatacc/bin:$PATH" bash firmware/nc_sbl/build.sh
bash firmware/nc_sbl/simcheck.sh
```

Toolchain `sh2eb-elf-`. Flags `-m2e -mb -Os -ffreestanding -fno-builtin -nostdlib
-nostartfiles`.

`-Os`, not `-O2`: the image must stay below `0x1540` (§4) and `-O2` overran it when the
block checksum went in. The loader is 5072 bytes with the read service in it, leaving
368 spare. Nothing here is cycle-timed — MMIO is volatile, the FWE wait is
a coarse poll count — so size wins.

build.sh fails the build if the entry is not `0xFFFF8000` at offset 0, or if the image
reaches `0x1540`.

Copy `nc_sbl.bin` to `assets/nc_sbl.bin` to embed it in the host tool.

### Simulator

`-DSBL_SIM` links the same sources low and redirects the whole `0xFFFF_xxxx` MMIO block
to `0x0003_xxxx`, which the generic GNU SH simulator maps. Offsets are preserved; only
the base moves.

The sim keeps the full register-write sequence, so control flow is validated. It skips
the three hardware-only steps: the FWE spin, the DPFR completion check, and the jsr into
the absent on-chip routine. Those are the bench's job.

`isotp_recv` is scripted under SIM: bsc 1, bsc 1 again (replay), bsc 3 (out of order),
bsc 2 with a wrong sum, bsc 2, then `37`. That walks the whole state machine.

---

## 12. After a failed write

Do not switch the ignition off. RAM is the only witness (R5).

`mx5rw write --image <any valid ROM> --postmortem` reads the record. Nothing is erased
or programmed; only the image's loader marker is used. The host runs the post-mortem
automatically when a write fails after the erase started.

How the host decides what it is talking to:

| probe | answer | meaning |
|---|---|---|
| `22 0B` | `62 0B …` | our loader is parked after a failure. Dump it live. |
| `3E 01` | silence | hung or dead |
| `3E 01` | `7F 3E 11` | our loader is still streaming. It did not fail; the host timed out first. |
| `3E 01` | `7E 01` | the loader is gone. Unlock, then probe `23`: |
| `23 …` | `7F 23 …` | boot ROM is back. Flash is blank or partial. |
| `23 …` | `63 …` | application firmware runs. Healthy PCM. |

In the last two cases the host re-uploads the loader in mode 3, which validates the
previous run's record (primary, then mirror) and serves it, then hands the PCM back
with `37`.

Bench-verified: on a healthy PCM the firmware's start-up damages the primary copy but
the mirror survives. In the boot-ROM case the primary copy survived.

Keep the log and both traces: `mx5rw-write-<stamp>.log`, `flash-sbl-<stamp>.asc`,
`flash-postmortem-<stamp>.asc`.

## 13. Failure history

| date | failure | cause | fix |
|---|---|---|---|
| 2026-09-02 | died in erase of block `0x2000`, ~460 FUBRA callbacks in, PCM back in boot ROM | external supervisor never fed | `wdt_service` mimics the boot ROM byte for byte (§7) |
| 2026-09-02 run 4 | write acknowledged; 7 blocks held the previous block's data | replay on the adapter path, raw stream has no counter | block sequence counter |
| 2026-09-02 run 5 | 5 blocks held the previous block's data, every bsc fresh and echoed | adapter swaps the payload under an intact ISO-TP head | block checksum, `'SEQ2'`, NRC `74` |
| 2026-09-02 run 6 | write clean; 4 blocks in the DUMP held the previous block's data | service `23` has no address echo — a late response is indistinguishable | host verifies the dump against the ROM checksum table and re-reads |

Rate on the SM2 USB adapter: roughly 2–5 stale blocks per 1016, both directions,
different addresses every run.

| date | finding |
|---|---|
| 2026-09-03 | A full read took 213 s. The trace showed 168 ms of every 208 ms block was the stock `23` handler, not the bus. Mode 4 serves reads from the loader instead: 38.1 s. |
| 2026-09-03 | romdrop leaves `00 01 FF FE "_WDS"` at `0x0FFB00`; mx5rw leaves it erased. The ECU does not write it - every factory read on the bench has it erased - so it is romdrop's own flash counter, not the car's. The counter a diagnostic tool reads is service `B1 00 B2 00`, which the ECU maintains separately. |
