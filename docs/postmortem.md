# Post-mortem: what to do when an SBL write dies mid-flash

The clean-room loader (`firmware/nc_sbl`) keeps a **black box** in on-chip RAM
while it erases and programs, and a **RAM vector table** so a CPU exception
lands in the loader instead of in the flash being erased. When a write fails,
`mx5rw` reads that record back over CAN — **without a power cycle**, which
would wipe RAM and with it the only evidence.

## Procedure

1. Do **not** turn the ignition off.
2. `mx5rw write` already runs the post-mortem automatically when a write fails
   after the erase started. To run it by hand:
   ```
   mx5rw write --image R --postmortem
   ```
   (`R` is any valid ROM image; only its loader marker is used. Nothing is
   erased or programmed.)
3. Read the report, then recover the PCM (romdrop / a fresh `mx5rw write`).
   Keep the three files from the working directory: `mx5rw-write-<stamp>.log`
   (the full transcript), `flash-sbl-<stamp>.asc` and `flash-postmortem-<stamp>.asc`.

## What the host finds on the bus

| Probe            | Answer        | Meaning                                                |
|------------------|---------------|--------------------------------------------------------|
| `22 0B`          | `62 0B …`     | our loader is **parked** after a failure — dump it live |
| `3E 01`          | silence       | **hung / dead**: nothing answers                        |
| `3E 01`          | `7F 3E 11`    | our loader is still **streaming** — it did not fail; the host timed out first |
| `3E 01`          | `7E 01`       | the loader is gone; the host then unlocks and probes `23` to tell the two cases apart: |
| `23 …`           | `7F 23 …`     | the **boot ROM** is back: the flash is blank/partial (reset from outside or crash mid-write) |
| `23 …`           | `63 …`        | the **application firmware** runs: a healthy PCM (the previous write completed, or nothing was ever written) |

In both of those cases the host re-uploads the loader in **mode 3** (post-mortem
only — no flash access), which validates the previous run's record (primary
copy 0xFFFF7FC0, mirror 0xFFFF1FC0) and serves it, then hands the PCM back with
`37`. Bench-verified on a healthy PCM: the firmware's start-up damages the primary
copy but the mirror survives. In the boot-ROM case the primary copy survived.

## The record

| word | field     | meaning                                                            |
|-----:|-----------|--------------------------------------------------------------------|
| 0    | magic     | `NCBB`                                                             |
| 1    | phase     | last phase reached (`bb_phase_name`): ENTRY … ERASE_CALL … DONE / FATAL |
| 2    | addr      | erase block base / program destination being worked on             |
| 3    | fubra     | F-ZTAT user-branch callbacks seen (0 = the on-chip routine never called back) |
| 4    | vector    | last exception vector, `0xFFFFFFFF` = none                         |
| 5    | exc count |                                                                    |
| 6    | exc PC    |                                                                    |
| 7    | FPFR      | last on-chip routine status                                        |
| 8    | heartbeat | 3.28 ms WDT overflows the loader saw and turned into heartbeat-pin toggles: run time so far |
| 9    | check     | record checksum                                                    |
| 10   | snapshot  | `RSTCSR<<24 | TCSR<<16 | FCCS<<8 | FTDAR` at loader entry          |
| 11   | source    | 0 none, 1 primary, 2 mirror, 3 live                                |

A recorded vector with a PC in flash (`< 0x100000`) means code was fetched from
the array being erased (HM §23.8.2); a PC inside the loader image is an offset
to look up in the ELF with objdump.

**WOVF is not the witness the manual makes it sound like.** On this PCM the
start-up code shared by the boot ROM and the application re-initialises the WDT
(TCSR 0x3C: interval timer, CKS 4) and clears `RSTCSR.WOVF`, so a mode-3 upload
always reads `RSTCSR 0x1F`, whatever reset came before it. It is only meaningful
if it is ever *set*.

## The external supervisor: the first real failures (2026-09-02)

The first two destructive writes (`mx5rw-write-20260902-100505.log`,
`…-102514.log`) died the same way, inside the on-chip erase of the very first
block:

```
last phase reached: 0x12 ERASE_CALL   working address 0x002000
F-ZTAT user-branch callbacks: 455 / 474     exceptions: none
```

The routine was calling back, then the PCM was back in its boot ROM. The first
guess — our loader's 52 ms reset-mode watchdog killed a routine that went quiet
— was implemented (interval mode, overflow counting) and refuted by run 2: zero
overflows, same death, almost the same callback count. A count that repeats
independently of what the loader does is a *time*, not progress.

The live ROM says what that time is. The boot ROM's watchdog-service routine
(ROM `0x04C4`, and `0x11F4` with a tick counter) and the Denso loader's
(`0xFFFF8388`) are the same code:

```
mov.b @0xFFFFEC10,r0 ; tst #0x80      TCSR.OVF set?  (interval timer, CKS 4: every 3.28 ms)
mov.w #0xA53C,@0xFFFFEC10             clear OVF, keep mode/clock
mov.w @0xFFFFF738,r1 ; xor #0x8000    toggle bit 15 of port F738
mov.w r1,@0xFFFFF738
```

Bit 15 of `0xFFFFF738` is the feed of an **external supervisor**. Everything
that runs on this PCM toggles it at ~150 Hz: the application, the boot ROM's
download handler, the Denso loader (through the F-ZTAT user-branch callback,
which is why the callback exists). Our loader never touched the pin, so about
1.5 s after the boot ROM handed over — 455/474 callbacks into the erase — the
supervisor pulled RES: no WOVF, no exception, no return, and the start-up code
then re-initialised the WDT so nothing on the chip remembered why. Worse, the
loader reset TCNT on every kick, so even the on-chip overflow could never have
toggled anything.

The loader now runs `wdt_service` byte-for-byte as the boot ROM does: TCNT is
never written, OVF is only cleared, the pin toggles once per overflow, and word 8
counts the toggles — a 3.28 ms run-time clock in the record. WDT reset mode is
armed only by `reset_into_new_firmware` after a `77`.

## NRC 0x67

A live loader reports a fatal exception as `7F 36 67 <vec> <pc23..16> <pc15..8>
<pc7..0>`; `mx5rw` decodes the vector and restores the PC's top byte
(`0xFF…` = RAM, `0x00…` = flash).

## NRC 0x68 — read-back mismatch

After each 128-byte program unit the loader reads the flash back and compares
it with what it was sent. A mismatch is `7F 36 68 <addr31..24> … <addr7..0>`,
the flash address of the first differing byte, and the loader parks (the block
is NOT acknowledged). The F-ZTAT routine had reported success, so this is a
flash or wiring problem, not a protocol one. `mx5rw` prints the address.

## NRC 0x73 — block out of sequence (bench, 2026-09-02, run 4)

The write "worked": every `36` was acknowledged and the read-back differed in
exactly seven 1 KB blocks, each holding the *previous* block's data — the
loader had received a replay of the block it had just programmed, and with no
sequence counter on the wire it programmed it again at the next address. The
host trace shows the correct bytes leaving `mx5rw`, so the replay is somewhere
between the adapter and the loader's ISO-TP reassembly (the SM2 is the prime
suspect; a loader-side cause is not excluded).

The data stream got a counter (`36 <bsc> <1024 bytes>`, bsc from 1, wrapping
`FF → 00`, answered `76 <bsc>`). Run 5 (`mx5rw-write-20260902-112616.log`)
showed it is not enough: five blocks (0x36C00, 0xD6800, 0xDB800, 0xF0C00,
0xF1000) again held the previous block's data, yet every `36` on the trace
carried a *fresh* counter that the loader echoed correctly and no block was
re-sent. The counter byte arrived new while the data bytes in the **same first
frame** were the previous block's — the payload is being swapped under an
intact head somewhere on the adapter path. A counter cannot see that; the block
needs its own checksum.

## NRC 0x74 — block checksum mismatch (run 5)

TransferData is now `36 <bsc> <sum32> <1024 bytes>`, where `sum32` is the
plain 32-bit sum of the block's big-endian words, and the loader checks it
before it programs anything:

| loader sees | answer | programmed? |
|---|---|---|
| `bsc == last + 1`, sum matches | `76 <bsc>` (after program + read-back) | yes |
| `bsc == last` (a replay) | `76 <last>` | **no** |
| any other bsc | `7F 36 73 <expected>` | no; the loader keeps listening, the host aborts |
| sum does not match the data | `7F 36 74 <sum the loader computed>` | **no**; the host re-sends |

Both "no" answers that the host re-sends on are safe by construction: a block
the loader HAS programmed is acknowledged, never applied twice. On a `74` the
host compares the loader's sum with the previous block's; when they are equal
the `note:` line says so ("it is the PREVIOUS block's data under this block's
counter"). `mx5rw` logs every re-send and the summary "N block(s) reached the
loader stale", and gives up on a block after four sends. The boot ROM and the
stock Denso loader still take the raw `36 <data>` stream, where a block is
NEVER re-sent (GitHub #12); the host picks the format from the loader's fourth
parameter word, `'SEQ2'` (`'SEQ1'`, the counter alone, was never shipped and
the host does not speak it).

## The read path lies too (run 6, 2026-09-02)

Run 6 wrote the same image with the checksummed stream: **no block was rejected**
(no `74`, no re-send, no `note:` line), and the five run-5 blocks came back
correct. But the dump differed again — four 1 KB blocks (0x1CC00, 0x2C800,
0x51000, 0x86800), each once more holding the *previous* block's data, plus the
expected 24 bytes of corrected checksum table.

That combination is the interesting part. For the flash to hold a stale block
now, the loader would have had to accept a payload whose 32-bit sum matched the
sum the host sent for it, under a counter it had not yet seen — and then read
each programmed 128-byte unit back from flash and find it equal. So suspicion
moves to the other direction, where nothing is checked at all: the dump is
built from `23 <addr> <len>` → `63 <data>`, and **the response carries no
address echo**. A response that arrives one message late is bit-for-bit
indistinguishable from the block that was asked for — which produces exactly
this signature. The same one-message-stale fault explains both directions.

Supporting evidence in the run-6 dump: of the ROM's own checksum ranges, only
`002000-0ADFFF` fails, and it contains all four blocks; substituting the image's
bytes for just those four makes every range valid. Nothing else in 1 MB is wrong.

`mx5rw read` now verifies the dump against that table before saving it. On a
failing range it re-reads the blocks holding the preceding block's bytes (the
stale signature), then, if the range still does not add up, the whole range,
and prints which blocks changed on the re-read. This is also the test that
tells the two causes apart: if a re-read returns different (checksum-valid)
bytes, the flash was fine and the first read was stale; if the same bytes keep
coming back, the flash really holds them.

## Bootloader blocks

EB0/EB1 (the boot block, 0x0000–0x1FFF) are never erased by the loader, so a
failed write leaves the PCM recoverable over CAN. Never use a CN400 boot-mode
erase to "clean up" first: it erases everything, including the evidence.
