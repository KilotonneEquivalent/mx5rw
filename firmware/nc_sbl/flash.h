#ifndef NC_SBL_FLASH_H
#define NC_SBL_FLASH_H

/*
 * flash.h — SH7058 F-ZTAT erase/program, our clean-room driver.
 *
 * Drives the on-chip Renesas F-ZTAT download API the documented way: download
 * the program/erase routines into RAM (pulse FCCS.SCO), then call them per unit.
 * Exact sequence and register conventions: docs/mx5-fztat-api.md.
 *
 * All functions return 0 on success, nonzero on failure. THIS IS THE
 * destructive half — a wrong parameter bricks an ECU. Bench-validate first.
 */

#include <stdint.h>

/* Download the program + erase routines into on-chip RAM and init each with the
 * flash clock. Call ONCE before any erase/program. */
/* Why flash_init() failed. These travel to the host as the NRC of the negative
 * response to the final loader block, so a probe run says exactly which step
 * broke instead of a single catch-all 0x72 (GitHub #25). Chosen to avoid 0x78
 * (responsePending) and 0x79, which the transfer loop already uses. */
#define FLASH_ERR_PROG_DOWNLOAD 0x71u  /* program routine: DPFR non-zero after SCO */
#define FLASH_ERR_PROG_INIT 0x72u      /* program routine: init at base+0x20 refused */
#define FLASH_ERR_ERASE_DOWNLOAD 0x73u /* erase routine: DPFR non-zero after SCO */
#define FLASH_ERR_ERASE_INIT 0x74u     /* erase routine: init at base+0x20 refused */
#define FLASH_ERR_FTDAR 0x61u          /* FTDAR.TDER still set: the chip refuses to download */
#define FLASH_ERR_DEST_RAM 0x62u       /* the DPFR seed did not stick: destination is not writable RAM */

/* Driver-local failures use negative values so they cannot be confused with
 * the downloaded routine's raw FPFR bit mask. sbl.c maps them to the dedicated
 * wire diagnostics below. */
#define FLASH_ERR_FWE_TIMEOUT (-2) /* FWE input never reflected high after driving its gate */
#define FLASH_ERR_FLER (-3)       /* FCCS.FLER says flash is in error-protection state */
#define FLASH_ERR_NOT_BLANK (-4)   /* erase returned success but block readback was not all FF */
#define FLASH_ERR_VERIFY (-5)      /* program returned success but the unit does not read back as sent */
#define FLASH_NRC_FWE_TIMEOUT 0x63u
#define FLASH_NRC_FLER 0x64u
#define FLASH_NRC_NOT_BLANK 0x65u
#define FLASH_NRC_VERIFY 0x68u /* trailing word = flash address of the first mismatching byte */

/* 0 on success, otherwise one of FLASH_ERR_* above. */
int flash_init(void);

/* Restore software and hardware flash protection. Safe to call on every exit
 * path, including when initialization only partially completed. */
void flash_shutdown(void);

/* On a *_INIT failure, the raw value the F-ZTAT init routine returned (its R0).
 * sbl_main appends it to the negative response so the trace shows exactly why the
 * routine refused (GitHub #25). */
extern volatile uint32_t g_flash_init_status;

/* The raw FPFR (R0) the downloaded erase/program routine returned on the most
 * recent flash_erase_block / flash_program_128 call; cleared on entry to each.
 * A non-zero value with FLER clear is one of the HW-manual bits (§23.4.3):
 *   bit 6 MD  FWE pin low or FLER set at call time
 *   bit 5 EE  the block/unit could not be erased/programmed
 *   bit 4 FK  FKEY was not 0x5A
 *   bit 3 EB  bad block number (erase only)
 *   bit 2 WD  data source lies in flash (program only)
 *   bit 1 WA  destination not 128-aligned / not flash (program only)
 *   bit 0 SF  summary fail
 * sbl_main appends it to the negative response so the bench trace names the
 * bit instead of a bare 0x72. */
extern volatile uint32_t g_flash_op_status;

/* Erase one block, given its flash base address (must be a real block base;
 * see FLASH_ERASE_BLOCKS). The public API deliberately accepts an address, but
 * the downloaded Renesas routine does not: flash_erase_block translates it to
 * the FEBS block selector, verifies the active FWE session, and blank-checks the
 * exact block span. FWE is released only by terminal flash_shutdown(). */
int flash_erase_block(uint32_t block_base);

/* Erase the 14 calibration/code blocks (0x2000..0x100000). Boot blocks
 * 0x0000/0x1000 are never touched. */
int flash_erase_all(void);

/* Program one 128-byte, 128-aligned unit. `src` points at exactly 128 bytes.
 * After the routine returns the unit is read back and compared with `src`: FPFR
 * = 0 says the routine ran, not that the flash holds the bytes. FLASH_ERR_VERIFY
 * is returned — with g_flash_op_status set to the address of the first
 * mismatching byte — when it does not. */
int flash_program_128(uint32_t dst, const void* src128);

#define FLASH_UNIT 0x80u /* program granularity: 128 bytes */

/* The SH7058 erase entry at 0xFFFF0810 takes an FEBS selector in R4, not a
 * flash address. Keep the address/selector pair in one table so validation,
 * erase ordering, and the ABI call cannot drift into separate hand-kept maps. */
typedef struct
{
    uint32_t base;
    uint32_t febs;
} FlashEraseBlock;

#define FLASH_NUM_ERASE_BLOCKS 14
extern const FlashEraseBlock FLASH_ERASE_BLOCKS[FLASH_NUM_ERASE_BLOCKS];

/* Pure address-to-FEBS lookup used by the destructive wrapper. Kept separate
 * from MMIO code so every mapping and rejection case can be host-tested. */
int flash_erase_febs(uint32_t block_base, uint32_t* febs);

/* The flash-counter / _WDS housekeeping region. It sits inside the 0xE0000 erase
 * block, so the up-front erase clears it, but the stock Denso loader then
 * deliberately SKIPS programming it (its program loop branches over these bytes)
 * and leaves them 0xFF for the ECU to re-stamp on the next reset.
 *
 * We match that: programming the image's own (possibly stale) counter bytes back
 * over a region the ECU manages itself is a needless divergence from the proven
 * behaviour. Exactly one 128-byte unit, and 0xFFB00 is unit-aligned relative to
 * the 0x2000 stream start, so it is skipped whole. See issue #22 and
 * docs/mx5-fztat-api.md section 8 (OQ#6). */
#define FLASH_WDS_START 0xFFB00u
#define FLASH_WDS_END 0xFFB80u

#endif /* NC_SBL_FLASH_H */
