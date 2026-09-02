/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#ifndef NC_SBL_BLACKBOX_H
#define NC_SBL_BLACKBOX_H

#include <stdint.h>

#define BB_MAGIC 0x4E434242u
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

#define BB_PHASE_ENTRY 0x01u
#define BB_PHASE_WDT_BSC 0x02u
#define BB_PHASE_VBR_RAM 0x03u
#define BB_PHASE_FLASH_INIT 0x04u
#define BB_PHASE_FWE_OK 0x05u
#define BB_PHASE_PROG_DL 0x06u
#define BB_PHASE_PROG_INIT_OK 0x07u
#define BB_PHASE_ERASE_DL 0x08u
#define BB_PHASE_ERASE_INIT_OK 0x09u
#define BB_PHASE_READY 0x0Au
#define BB_PHASE_ERASE_78 0x10u
#define BB_PHASE_ERASE_FWE 0x11u
#define BB_PHASE_ERASE_CALL 0x12u
#define BB_PHASE_ERASE_RET 0x13u
#define BB_PHASE_ERASE_VERIFIED 0x14u
#define BB_PHASE_ERASE_DONE 0x15u
#define BB_PHASE_PROG_CALL 0x20u
#define BB_PHASE_PROG_RET 0x21u
#define BB_PHASE_FAILED 0x30u
#define BB_PHASE_DONE 0x31u
#define BB_PHASE_FATAL 0xEEu

#define BB_PREV_WORDS 12
#define BB_PREV_SNAPSHOT 10
#define BB_PREV_SOURCE 11
#define BB_SOURCE_NONE 0u
#define BB_SOURCE_PRIMARY 1u
#define BB_SOURCE_MIRROR 2u
#define BB_SOURCE_LIVE 3u

void bb_init(void);

void bb_phase(uint32_t phase);
void bb_set(int word, uint32_t value);
void bb_fubra_kick(void);
void bb_wdt_tick(void);
void bb_record_exception(uint32_t vec, uint32_t pc);

uint32_t bb_word(uint32_t idx, int live);

#endif
