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

#include "blackbox.h"
#include "io.h"
#include "vectors.h"

/* Watchdog service — the downloaded routine takes a kick callback in R5 during
 * long ops. Provided by the loader (sbl.c). */
extern void wdt_service(void);

/* What the routine actually gets as its user branch (FUBRA): the same kick, but
 * counted in the black box, so a post-mortem can tell "the routine never called
 * us" from "it was calling us right up to the end". Must stay in RAM and touch no
 * flash (HM §23.8.2) — it is called from inside the erase/program routine. */
static void __attribute__((unused)) fztat_user_branch(void) /* unused only in the SIM build */
{
    bb_fubra_kick();
}

/* The captured loader drives PD8 high to assert the board's FWE gate. F740 is
 * PDIOR (direction), F746 is PDDR (data); setting data before direction avoids
 * a low-going output glitch. */
#define FWE_PORT_F740 IO(0xFFFFF740u)
#define FWE_PORT_F746 IO(0xFFFFF746u)
#define FWE_PORT_BIT 0x0100u

/* At the SH7058's maximum 80 MHz, even an impossible one-cycle iteration makes
 * this at least 100 ms. A real volatile-MMIO poll plus watchdog kick is much
 * longer. FWE is a sampled pin level, not a flash operation; the Renesas
 * procedure specifies no seconds-long settling interval. */
#define FWE_WAIT_POLLS 8000000u

/* Downloaded-routine bases: DPFR@+0, execute@+0x10, init@+0x20. IO() keeps them
 * real (0xFFFF0000/0800) on hardware and redirects them low under SIM. */
#define PROG_BASE IO(0xFFFF0000u)
#define ERAS_BASE IO(0xFFFF0800u)

/* On-chip routine entry ABIs (SH: first arg R4, second R5, return R0). */
typedef int (*init_fn)(uint32_t fpefeq, void (*wdt)(void));

/* The raw R0 the F-ZTAT init routine returned on the last failure, for the wire
 * diagnostic in sbl_main (GitHub #25). volatile so it is not optimised away. */
volatile uint32_t g_flash_init_status = 0;
/* Same idea for the execute calls: the erase/program routine's raw FPFR. Kept
 * separate from the FLER override below so the wire carries what the routine
 * actually said, not our interpretation of it. */
volatile uint32_t g_flash_op_status = 0;
typedef int (*prog_fn)(const void* src128, uint32_t dst);
typedef int (*eras_fn)(uint32_t febs);

/* An erase success code is not enough for a destructive loader: verify the
 * exact mapped span before the host is told it may proceed. The CPU executes
 * from RAM, FKEY is already 0, and the Renesas routine has returned, so normal
 * user-MAT reads are valid. Reading during the routine itself would set FLER;
 * this function is deliberately called only after it returns. */
static int verify_erased(uint32_t begin, uint32_t end)
{
#ifndef SBL_SIM
    for (uint32_t address = begin; address < end; ++address)
    {
        if ((address & 0xFFu) == 0u)
        {
            wdt_service();
        }
        if (flash_r8(address) != 0xFFu)
        {
            return FLASH_ERR_NOT_BLANK;
        }
    }
#else
    (void)begin;
    (void)end;
#endif
    return 0;
}

static inline void set_vbr0(void)
{
#ifndef SBL_SIM
    /* Downloaded code resolves its exception vectors relative to VBR. */
    __asm__ volatile("mov #0, r0\n\t"
                     "ldc r0, vbr" ::
                         : "r0");
#endif
}

static void fwe_disable(void)
{
    w16(FWE_PORT_F746, (uint16_t)(r16(FWE_PORT_F746) & ~FWE_PORT_BIT));
    w16(FWE_PORT_F740, (uint16_t)(r16(FWE_PORT_F740) & ~FWE_PORT_BIT));
}

void flash_shutdown(void)
{
    w8(FKEY, 0); /* software protection first */
    fwe_disable();
}

/* Assert flash-write-enable and wait for FCCS to reflect the actual FWE pin.
 * A missing gate must fail while the image is still intact, not strand the host
 * forever on the final loader frame. FLER cannot be repaired in software (the
 * hardware manual requires reset/standby), so report it immediately too. */
static int fwe_enable_wait(void)
{
    w16(FWE_PORT_F746, (uint16_t)(r16(FWE_PORT_F746) | FWE_PORT_BIT));
    w16(FWE_PORT_F740, (uint16_t)(r16(FWE_PORT_F740) | FWE_PORT_BIT));
#ifndef SBL_SIM
    for (uint32_t polls = 0; polls < FWE_WAIT_POLLS; ++polls)
    {
        const uint8_t status = r8(FCCS);
        if ((status & FCCS_FLER) != 0u)
        {
            flash_shutdown();
            return FLASH_ERR_FLER;
        }
        if ((status & FCCS_FWE) != 0u)
        {
            return 0;
        }
        wdt_service();
    }
    flash_shutdown();
    return FLASH_ERR_FWE_TIMEOUT;
#else
    /* The generic SH simulator has no FWE pin or flash controller. */
    return 0;
#endif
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
    /* The download needed VBR = 0; everything from here on — including the
     * routine's own execution — must vector through RAM (HM §23.8.2). */
    vectors_install();

#ifndef SBL_SIM
    /* Two distinct failures, reported distinctly: the on-chip download not
     * landing at all, and the routine refusing its init parameters. They point at
     * completely different things, and a single code cannot tell them apart -- see
     * FLASH_ERR_* in flash.h and GitHub #25. */
    if (r8(base) != 0) /* DPFR: 0 = download OK */
    {
        return is_program ? FLASH_ERR_PROG_DOWNLOAD : FLASH_ERR_ERASE_DOWNLOAD;
    }
    bb_phase(is_program ? BB_PHASE_PROG_DL : BB_PHASE_ERASE_DL);
    {
        const int init_ret = ((init_fn)(uintptr_t)(base + 0x20))(FPEFEQ_40MHZ, fztat_user_branch);
        if (init_ret != 0)
        {
            /* Keep the routine's ACTUAL return status (its R0) so the wire can
             * carry it back — "init refused" alone did not tell us why (GitHub
             * #25). sbl_main reads this and appends it to the negative response. */
            g_flash_init_status = (uint32_t)init_ret;
            return is_program ? FLASH_ERR_PROG_INIT : FLASH_ERR_ERASE_INIT;
        }
    }
    bb_phase(is_program ? BB_PHASE_PROG_INIT_OK : BB_PHASE_ERASE_INIT_OK);
    return 0;
#else
    bb_phase(is_program ? BB_PHASE_PROG_INIT_OK : BB_PHASE_ERASE_INIT_OK);
    return 0; /* routine absent in the sim; register sequence validated */
#endif
}

int flash_init(void)
{
    /* Renesas' user-program sequence raises FWE before download/init and keeps
     * it high through execution. There is no documented low->high re-entry
     * between init and execute, so success deliberately leaves FWE asserted;
     * sbl.c calls flash_shutdown() on every terminal path. FKEY remains locked
     * except inside a download or execute call. */
    bb_phase(BB_PHASE_FLASH_INIT);
    int rc = fwe_enable_wait();
    if (rc == 0)
    {
        bb_phase(BB_PHASE_FWE_OK);
        rc = fztat_download(1); /* program */
    }
    if (rc == 0)
    {
        rc = fztat_download(0); /* erase */
    }
    if (rc != 0)
    {
        flash_shutdown();
    }
    else
    {
        bb_phase(BB_PHASE_READY);
    }
    return rc;
}

int flash_program_128(uint32_t dst, const void* src128)
{
    g_flash_op_status = 0;
    if (dst < FLASH_CAL_START || (dst + FLASH_UNIT - 1) > (FLASH_END - 1))
    {
        return -1; /* out of the writable range */
    }
    const int fwe_rc = fwe_enable_wait();
    if (fwe_rc != 0)
    {
        return fwe_rc;
    }
    w8(FKEY, 0x5A); /* enable execute */
    bb_set(BB_W_ADDR, dst);
    bb_phase(BB_PHASE_PROG_CALL);
    int r;
#ifndef SBL_SIM
    r = ((prog_fn)(uintptr_t)(PROG_BASE + 0x10))(src128, dst); /* R4=src, R5=dst */
#else
    (void)src128;
    r = 0;
#endif
    g_flash_op_status = (uint32_t)r;
    bb_set(BB_W_FPFR, (uint32_t)r);
    bb_phase(BB_PHASE_PROG_RET);
    w8(FKEY, 0);
    if ((r8(FCCS) & FCCS_FLER) != 0u)
    {
        r = FLASH_ERR_FLER;
    }
    if (r == 0)
    {
        /* Read the unit back. Same footing as verify_erased(): the routine has
         * returned, FKEY is 0 again, so user-MAT reads are ordinary reads. */
#ifndef SBL_SIM
        const uint8_t* src = (const uint8_t*)src128;
        for (uint32_t i = 0; i < FLASH_UNIT; ++i)
        {
            if (flash_r8(dst + i) != src[i])
            {
                g_flash_op_status = dst + i; /* the wire carries WHERE, not an FPFR */
                r = FLASH_ERR_VERIFY;
                break;
            }
        }
#endif
    }
    if (r != 0)
    {
        flash_shutdown();
    }
    return r; /* FPFR: 0 = OK */
}

int flash_erase_block(uint32_t block_base)
{
    uint32_t febs = 0;
    g_flash_op_status = 0;
    /* Reject an in-range but non-base address before asserting flash write
     * enable. This is both an ABI guard and a destructive-operation guard. */
    if (flash_erase_febs(block_base, &febs) != 0)
    {
        return -1;
    }
    uint32_t block_end = FLASH_END;
    for (int i = 0; i < FLASH_NUM_ERASE_BLOCKS; ++i)
    {
        if (FLASH_ERASE_BLOCKS[i].base == block_base)
        {
            if (i + 1 < FLASH_NUM_ERASE_BLOCKS)
            {
                block_end = FLASH_ERASE_BLOCKS[i + 1].base;
            }
            break;
        }
    }
    if (block_end <= block_base || block_end > FLASH_END)
    {
        return -1; /* corrupt/non-monotonic map: never guess a destructive span */
    }
    bb_set(BB_W_ADDR, block_base);
    const int fwe_rc = fwe_enable_wait();
    if (fwe_rc != 0)
    {
        return fwe_rc;
    }
    bb_phase(BB_PHASE_ERASE_FWE);
    w8(FKEY, 0x5A);
    bb_phase(BB_PHASE_ERASE_CALL);
    int r;
#ifndef SBL_SIM
    r = ((eras_fn)(uintptr_t)(ERAS_BASE + 0x10))(febs); /* R4 = FEBS selector */
#else
    (void)febs;
    r = 0;
#endif
    g_flash_op_status = (uint32_t)r;
    bb_set(BB_W_FPFR, (uint32_t)r);
    bb_phase(BB_PHASE_ERASE_RET);
    w8(FKEY, 0);
    if ((r8(FCCS) & FCCS_FLER) != 0u)
    {
        r = FLASH_ERR_FLER;
    }
    if (r == 0)
    {
        r = verify_erased(block_base, block_end);
        /* A forbidden/read-overlapping flash access can itself latch FLER. Read
         * it again after the scan so an all-ones bus value cannot masquerade as
         * a successfully blank block. */
        if ((r8(FCCS) & FCCS_FLER) != 0u)
        {
            r = FLASH_ERR_FLER;
        }
        if (r == 0)
        {
            bb_phase(BB_PHASE_ERASE_VERIFIED);
        }
    }
    if (r != 0)
    {
        flash_shutdown();
    }
    return r;
}

int flash_erase_all(void)
{
    for (int i = 0; i < FLASH_NUM_ERASE_BLOCKS; ++i)
    {
        wdt_service();
        const int rc = flash_erase_block(FLASH_ERASE_BLOCKS[i].base);
        if (rc != 0)
        {
            return rc;
        }
    }
    return 0;
}
