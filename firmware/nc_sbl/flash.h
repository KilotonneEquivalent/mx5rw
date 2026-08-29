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

/* 0 on success, otherwise one of FLASH_ERR_* above. */
int flash_init(void);

/* On a *_INIT failure, the raw value the F-ZTAT init routine returned (its R0).
 * sbl_main appends it to the negative response so the trace shows exactly why the
 * routine refused (GitHub #25). */
extern volatile uint32_t g_flash_init_status;

/* Erase one block, given its flash base address (must be a real block base;
 * see FLASH_ERASE_BASES). Includes the FWE bracket. */
int flash_erase_block(uint32_t block_base);

/* Erase the 14 calibration/code blocks (0x2000..0x100000). Boot blocks
 * 0x0000/0x1000 are never touched. */
int flash_erase_all(void);

/* Program one 128-byte, 128-aligned unit. `src` points at exactly 128 bytes. */
int flash_program_128(uint32_t dst, const void* src128);

#define FLASH_UNIT 0x80u /* program granularity: 128 bytes */
#define FLASH_NUM_ERASE_BASES 14
extern const uint32_t FLASH_ERASE_BASES[FLASH_NUM_ERASE_BASES];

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
