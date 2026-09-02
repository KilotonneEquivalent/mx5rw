#ifndef NC_SBL_BLACKBOX_H
#define NC_SBL_BLACKBOX_H

/*
 * blackbox.h — a flight recorder the loader keeps in on-chip RAM.
 *
 * A bench write that goes silent mid-erase leaves the trace with nothing but
 * the last `7F 36 78`. The PCM either hung or reset, and after either the only
 * witness is RAM: an SH7058 internal reset does not clear it. So the loader
 * records where it got to in a small, checksummed record OUTSIDE its own image
 * and stack, and a post-mortem upload of the same loader (SBL_MODE_POSTMORTEM)
 * reads it back over CAN before anyone touches the power. (RSTCSR.WOVF is
 * captured too, but the boot ROM's start-up clears it — bench, 2026-09-02 — so
 * it is not the witness the HM makes it sound like.)
 *
 * Two copies are kept, because the boot ROM's own RAM use between the crash and
 * the re-upload is only partly known (spec 018 puts its download state at
 * 0xFFFFBFB0..0xFFFFBFC4, and its stack grows down from 0xFFFFBFA0). Neither
 * copy is inside the loader image (0xFFFF8000+), its stack, or the F-ZTAT
 * download slots (0xFFFF0000..0xFFFF0FFF). Whichever validates is reported.
 *
 * Record layout (big-endian words):
 *   0  magic 'NCBB'
 *   1  phase            last BB_PHASE_* reached
 *   2  address          erase block base / program destination of that phase
 *   3  user-branch count  times the F-ZTAT routine called our FUBRA callback
 *   4  last vector      0xFFFFFFFF = none; else the SH exception vector number
 *   5  exception count
 *   6  exception PC     the PC the CPU stacked for the last exception
 *   7  last FPFR        the erase/program routine's R0 on its last return
 *   8  heartbeat ticks  3.28 ms WDT overflows seen by wdt_service, each one a
 *                       toggle of the external-supervisor pin: run time so far
 *   9  checksum         xor(words 0..8) ^ 0xA5A5A5A5
 */

#include <stdint.h>

#define BB_MAGIC 0x4E434242u /* 'NCBB' */
#define BB_WORDS 10

#define BB_W_MAGIC 0
#define BB_W_PHASE 1
#define BB_W_ADDR 2
#define BB_W_FUBRA 3
#define BB_W_VECTOR 4
#define BB_W_EXC_COUNT 5
#define BB_W_EXC_PC 6
#define BB_W_FPFR 7
#define BB_W_WDT_TICKS 8
#define BB_W_CHECK 9

#define BB_NO_VECTOR 0xFFFFFFFFu

/* Phases, in the order a full write passes through them. The host decodes the
 * numbers (Mx5Writer::describe_post_mortem), so renumbering breaks the tool. */
#define BB_PHASE_ENTRY 0x01u          /* sbl_main entered */
#define BB_PHASE_WDT_BSC 0x02u        /* BSC written, WDT = 3.28 ms heartbeat clock */
#define BB_PHASE_VBR_RAM 0x03u        /* RAM vector table installed */
#define BB_PHASE_FLASH_INIT 0x04u     /* flash_init entered */
#define BB_PHASE_FWE_OK 0x05u         /* FCCS.FWE reflected the gate */
#define BB_PHASE_PROG_DL 0x06u        /* program routine downloaded (DPFR 0) */
#define BB_PHASE_PROG_INIT_OK 0x07u   /* program routine init accepted */
#define BB_PHASE_ERASE_DL 0x08u       /* erase routine downloaded (DPFR 0) */
#define BB_PHASE_ERASE_INIT_OK 0x09u  /* erase routine init accepted */
#define BB_PHASE_READY 0x0Au          /* flash_init returned 0 */
#define BB_PHASE_ERASE_78 0x10u       /* 7F 36 78 confirmed on the bus; addr = block */
#define BB_PHASE_ERASE_FWE 0x11u      /* FWE re-checked before the erase call */
#define BB_PHASE_ERASE_CALL 0x12u     /* inside the on-chip erase routine */
#define BB_PHASE_ERASE_RET 0x13u      /* erase routine returned; fpfr = R0 */
#define BB_PHASE_ERASE_VERIFIED 0x14u /* block read back blank */
#define BB_PHASE_ERASE_DONE 0x15u     /* all blocks erased, 76 sent */
#define BB_PHASE_PROG_CALL 0x20u      /* inside the on-chip program routine; addr = dest */
#define BB_PHASE_PROG_RET 0x21u       /* program routine returned; fpfr = R0 */
#define BB_PHASE_FAILED 0x30u         /* negative response sent, loader halted */
#define BB_PHASE_DONE 0x31u           /* 77 sent */
#define BB_PHASE_FATAL 0xEEu          /* fatal CPU exception (see vectors.S) */

/* Words the post-mortem service (`22 <idx>`) can read: a record, then the
 * register snapshot the loader took at its own entry, then where the record came
 * from: 0 = no valid previous record, 1 = primary copy, 2 = mirror copy, 3 = the
 * halted loader's own live record (it did not crash; it refused and parked).
 * Snapshot and source follow the record, so their indices move with BB_WORDS. */
#define BB_PREV_WORDS 12
#define BB_PREV_SNAPSHOT 10 /* RSTCSR<<24 | TCSR<<16 | FCCS<<8 | FTDAR, read at entry */
#define BB_PREV_SOURCE 11
#define BB_SOURCE_NONE 0u
#define BB_SOURCE_PRIMARY 1u
#define BB_SOURCE_MIRROR 2u
#define BB_SOURCE_LIVE 3u

/* Call FIRST in sbl_main, before wdt_init touches the WDT: snapshots the
 * previous record and the reset/flash registers, then starts a fresh record. */
void bb_init(void);

void bb_phase(uint32_t phase);
void bb_set(int word, uint32_t value);
/* The FUBRA callback handed to the on-chip routines: counts the call and kicks
 * the watchdog. */
void bb_fubra_kick(void);
/* wdt_service found OVF set and toggled the heartbeat pin: one 3.28 ms tick. */
void bb_wdt_tick(void);
void bb_record_exception(uint32_t vec, uint32_t pc);

/* The record the post-mortem service reports, 0..BB_PREV_WORDS-1 (else 0).
 * `live` = 0: the previous run's record as found in RAM at entry (the
 * SBL_MODE_POSTMORTEM re-upload); `live` = 1: this run's own record, served by
 * a loader that halted after a refused/failed step. Word BB_PREV_SNAPSHOT is
 * this run's entry snapshot either way. */
uint32_t bb_word(uint32_t idx, int live);

#endif /* NC_SBL_BLACKBOX_H */
