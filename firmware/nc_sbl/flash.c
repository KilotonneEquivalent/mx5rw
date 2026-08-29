/*
 * flash.c — SH7058 F-ZTAT erase/program (clean-room). See flash.h and
 * docs/mx5-fztat-api.md for the reverse-engineered, address-anchored method.
 *
 * The on-chip Renesas program/erase routines are downloaded to RAM by pulsing
 * FCCS.SCO, then invoked through function pointers using the SH ABI (R4=arg1,
 * R5=arg2, R0=return). We author none of that on-chip code — we drive its
 * documented download-and-call contract.
 *
 * SIM: under -DSBL_SIM the on-chip routines don't exist and the P4 registers are
 * redirected to low RAM (io.h IO()). We keep the full register-write SEQUENCE
 * (so control flow is validated) but skip the three hardware-only steps: the FWE
 * spin, the DPFR completion check, and the jsr into the (absent) routine. Those
 * are the bench's job; the sim proves the loader's own logic doesn't fault.
 */

#include "flash.h"

#include "io.h"

/* Watchdog service — the downloaded routine takes a kick callback in R5 during
 * long ops. Provided by the loader (sbl.c). */
extern void wdt_service(void);

/* FWE gate lines (inference, comms/anatomy RE). */
#define FWE_PORT_F740 IO(0xFFFFF740u)
#define FWE_PORT_F746 IO(0xFFFFF746u)
#define FWE_PORT_BIT 0x0100u

/* Downloaded-routine bases: DPFR@+0, execute@+0x10, init@+0x20. IO() keeps them
 * real (0xFFFF0000/0800) on hardware and redirects them low under SIM. */
#define PROG_BASE IO(0xFFFF0000u)
#define ERAS_BASE IO(0xFFFF0800u)

/* On-chip routine entry ABIs (SH: first arg R4, second R5, return R0). */
typedef int (*init_fn)(uint32_t fpefeq, void (*wdt)(void));

/* The raw R0 the F-ZTAT init routine returned on the last failure, for the wire
 * diagnostic in sbl_main (GitHub #25). volatile so it is not optimised away. */
volatile uint32_t g_flash_init_status = 0;
typedef int (*prog_fn)(const void* src128, uint32_t dst);
typedef int (*eras_fn)(uint32_t block_base);

const uint32_t FLASH_ERASE_BASES[FLASH_NUM_ERASE_BASES] = {
    0x002000, 0x003000, 0x004000, 0x005000, 0x006000, 0x007000, 0x008000,
    0x020000, 0x040000, 0x060000, 0x080000, 0x0A0000, 0x0C0000, 0x0E0000,
};

static inline void set_vbr0(void)
{
#ifndef SBL_SIM
    /* Downloaded code resolves its exception vectors relative to VBR. */
    __asm__ volatile("mov #0, r0\n\t"
                     "ldc r0, vbr" ::
                         : "r0");
#endif
}

/* Assert flash-write-enable and wait for FCCS.FWE (bit7). Spins forever on real
 * hardware if FWE never asserts — an open question flagged in the RE doc. */
static void fwe_enable_wait(void)
{
    w16(FWE_PORT_F746, (uint16_t)(r16(FWE_PORT_F746) | FWE_PORT_BIT));
    w16(FWE_PORT_F740, (uint16_t)(r16(FWE_PORT_F740) | FWE_PORT_BIT));
#ifndef SBL_SIM
    while (!(r8(FCCS) & 0x80))
    {
        wdt_service();
    }
#endif
}

static void fwe_disable(void)
{
    w16(FWE_PORT_F746, (uint16_t)(r16(FWE_PORT_F746) & ~FWE_PORT_BIT));
    w16(FWE_PORT_F740, (uint16_t)(r16(FWE_PORT_F740) & ~FWE_PORT_BIT));
}

/* Download one routine: `is_program` selects program (FPCS, slot 0, PROG_BASE)
 * vs erase (FECS, slot 1, ERAS_BASE), then init it with the flash clock. */
static int fztat_download(int is_program)
{
    const uint32_t base = is_program ? PROG_BASE : ERAS_BASE;

    if (is_program)
    {
        w8(FPCS, 1);
    }
    else
    {
        w8(FECS, 1);
    }
    const uint8_t tda = (uint8_t)(is_program ? 0 : 1);
    w8(FTDAR, tda);
#ifndef SBL_SIM
    /* FTDAR bit 7 is the transfer-destination ERROR flag. If it is still set the
     * chip refuses the download, and every later attempt fails the same way -- a
     * failure that looks identical to "the download did not land" but is not.
     * Read it back and say so (GitHub #25). */
    if ((r8(FTDAR) & 0x80u) != 0u)
    {
        return FLASH_ERR_FTDAR;
    }
#endif
    w8(FKEY, FKEY_UNLOCK); /* 0xA5 unlock download */
    set_vbr0();
    w8(base, 0xFF); /* seed DPFR */
#ifndef SBL_SIM
    /* The seed must stick, or the destination is not writable RAM at all and the
     * DPFR check below would blame the download for a memory-map problem. */
    if (r8(base) != 0xFFu)
    {
        w8(FKEY, 0);
        return FLASH_ERR_DEST_RAM;
    }
#endif
    w8(FCCS, FCCS_SCO); /* SCO=1: synchronous download */
    __asm__ volatile("nop\n\tnop\n\tnop\n\tnop");
    w8(FKEY, 0); /* lock */

#ifndef SBL_SIM
    /* Two distinct failures, reported distinctly: the on-chip download not
     * landing at all, and the routine refusing its init parameters. They point at
     * completely different things, and a single code cannot tell them apart -- see
     * FLASH_ERR_* in flash.h and GitHub #25. */
    if (r8(base) != 0) /* DPFR: 0 = download OK */
    {
        return is_program ? FLASH_ERR_PROG_DOWNLOAD : FLASH_ERR_ERASE_DOWNLOAD;
    }
    {
        const int init_ret = ((init_fn)(uintptr_t)(base + 0x20))(FPEFEQ_40MHZ, wdt_service);
        if (init_ret != 0)
        {
            /* Keep the routine's ACTUAL return status (its R0) so the wire can
             * carry it back — "init refused" alone did not tell us why (GitHub
             * #25). sbl_main reads this and appends it to the negative response. */
            g_flash_init_status = (uint32_t)init_ret;
            return is_program ? FLASH_ERR_PROG_INIT : FLASH_ERR_ERASE_INIT;
        }
    }
    return 0;
#else
    return 0; /* routine absent in the sim; register sequence validated */
#endif
}

int flash_init(void)
{
    int rc = fztat_download(1); /* program */
    if (rc != 0)
    {
        return rc;
    }
    rc = fztat_download(0); /* erase */
    return rc;
}

int flash_program_128(uint32_t dst, const void* src128)
{
    if (dst < FLASH_CAL_START || (dst + FLASH_UNIT - 1) > (FLASH_END - 1))
    {
        return -1; /* out of the writable range */
    }
    fwe_enable_wait();
    w8(FKEY, 0x5A); /* enable execute */
    int r;
#ifndef SBL_SIM
    r = ((prog_fn)(uintptr_t)(PROG_BASE + 0x10))(src128, dst); /* R4=src, R5=dst */
#else
    (void)src128;
    r = 0;
#endif
    w8(FKEY, 0);
    fwe_disable();
    return r; /* FPFR: 0 = OK */
}

int flash_erase_block(uint32_t block_base)
{
    if (block_base < FLASH_CAL_START || block_base > (FLASH_END - 1))
    {
        return -1;
    }
    fwe_enable_wait();
    w8(FKEY, 0x5A);
    int r;
#ifndef SBL_SIM
    r = ((eras_fn)(uintptr_t)(ERAS_BASE + 0x10))(block_base); /* R4 = block base */
#else
    r = 0;
#endif
    w8(FKEY, 0);
    fwe_disable();
    return r;
}

int flash_erase_all(void)
{
    for (int i = 0; i < FLASH_NUM_ERASE_BASES; ++i)
    {
        wdt_service();
        if (flash_erase_block(FLASH_ERASE_BASES[i]) != 0)
        {
            return -1;
        }
    }
    return 0;
}
