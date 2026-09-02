/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#include "flash.h"

#include "blackbox.h"
#include "io.h"
#include "vectors.h"

extern void wdt_service(void);

static void __attribute__((unused)) fztat_user_branch(void)
{
    bb_fubra_kick();
}

#define FWE_PORT_F740 IO(0xFFFFF740u)
#define FWE_PORT_F746 IO(0xFFFFF746u)
#define FWE_PORT_BIT 0x0100u

#define FWE_WAIT_POLLS 8000000u

#define PROG_BASE IO(0xFFFF0000u)
#define ERAS_BASE IO(0xFFFF0800u)

typedef int (*init_fn)(uint32_t fpefeq, void (*wdt)(void));

volatile uint32_t g_flash_init_status = 0;
volatile uint32_t g_flash_op_status = 0;
typedef int (*prog_fn)(const void* src128, uint32_t dst);
typedef int (*eras_fn)(uint32_t febs);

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
    w8(FKEY, 0);
    fwe_disable();
}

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
    return 0;
#endif
}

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
    if ((r8(FTDAR) & 0x80u) != 0u)
    {
        return FLASH_ERR_FTDAR;
    }
#endif
    w8(FKEY, FKEY_UNLOCK);
    set_vbr0();
    w8(base, 0xFF);
#ifndef SBL_SIM
    if (r8(base) != 0xFFu)
    {
        w8(FKEY, 0);
        return FLASH_ERR_DEST_RAM;
    }
#endif
    w8(FCCS, FCCS_SCO);
    __asm__ volatile("nop\n\tnop\n\tnop\n\tnop");
    w8(FKEY, 0);
    vectors_install();

#ifndef SBL_SIM
    if (r8(base) != 0)
    {
        return is_program ? FLASH_ERR_PROG_DOWNLOAD : FLASH_ERR_ERASE_DOWNLOAD;
    }
    bb_phase(is_program ? BB_PHASE_PROG_DL : BB_PHASE_ERASE_DL);
    {
        const int init_ret = ((init_fn)(uintptr_t)(base + 0x20))(FPEFEQ_40MHZ, fztat_user_branch);
        if (init_ret != 0)
        {
            g_flash_init_status = (uint32_t)init_ret;
            return is_program ? FLASH_ERR_PROG_INIT : FLASH_ERR_ERASE_INIT;
        }
    }
    bb_phase(is_program ? BB_PHASE_PROG_INIT_OK : BB_PHASE_ERASE_INIT_OK);
    return 0;
#else
    bb_phase(is_program ? BB_PHASE_PROG_INIT_OK : BB_PHASE_ERASE_INIT_OK);
    return 0;
#endif
}

int flash_init(void)
{
    bb_phase(BB_PHASE_FLASH_INIT);
    int rc = fwe_enable_wait();
    if (rc == 0)
    {
        bb_phase(BB_PHASE_FWE_OK);
        rc = fztat_download(1);
    }
    if (rc == 0)
    {
        rc = fztat_download(0);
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
        return -1;
    }
    const int fwe_rc = fwe_enable_wait();
    if (fwe_rc != 0)
    {
        return fwe_rc;
    }
    w8(FKEY, 0x5A);
    bb_set(BB_W_ADDR, dst);
    bb_phase(BB_PHASE_PROG_CALL);
    int r;
#ifndef SBL_SIM
    r = ((prog_fn)(uintptr_t)(PROG_BASE + 0x10))(src128, dst);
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
#ifndef SBL_SIM
        const uint8_t* src = (const uint8_t*)src128;
        for (uint32_t i = 0; i < FLASH_UNIT; ++i)
        {
            if (flash_r8(dst + i) != src[i])
            {
                g_flash_op_status = dst + i;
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
    return r;
}

int flash_erase_block(uint32_t block_base)
{
    uint32_t febs = 0;
    g_flash_op_status = 0;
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
        return -1;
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
    r = ((eras_fn)(uintptr_t)(ERAS_BASE + 0x10))(febs);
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
