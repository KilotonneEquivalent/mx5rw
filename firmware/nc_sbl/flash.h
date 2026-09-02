/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#ifndef NC_SBL_FLASH_H
#define NC_SBL_FLASH_H

#include <stdint.h>

#define FLASH_ERR_PROG_DOWNLOAD 0x71u
#define FLASH_ERR_PROG_INIT 0x72u
#define FLASH_ERR_ERASE_DOWNLOAD 0x73u
#define FLASH_ERR_ERASE_INIT 0x74u
#define FLASH_ERR_FTDAR 0x61u
#define FLASH_ERR_DEST_RAM 0x62u

#define FLASH_ERR_FWE_TIMEOUT (-2)
#define FLASH_ERR_FLER (-3)
#define FLASH_ERR_NOT_BLANK (-4)
#define FLASH_ERR_VERIFY (-5)
#define FLASH_NRC_FWE_TIMEOUT 0x63u
#define FLASH_NRC_FLER 0x64u
#define FLASH_NRC_NOT_BLANK 0x65u
#define FLASH_NRC_VERIFY 0x68u

int flash_init(void);

void flash_shutdown(void);

extern volatile uint32_t g_flash_init_status;

extern volatile uint32_t g_flash_op_status;

int flash_erase_block(uint32_t block_base);

int flash_erase_all(void);

int flash_program_128(uint32_t dst, const void* src128);

#define FLASH_UNIT 0x80u

typedef struct
{
    uint32_t base;
    uint32_t febs;
} FlashEraseBlock;

#define FLASH_NUM_ERASE_BLOCKS 14
extern const FlashEraseBlock FLASH_ERASE_BLOCKS[FLASH_NUM_ERASE_BLOCKS];

int flash_erase_febs(uint32_t block_base, uint32_t* febs);

#define FLASH_WDS_START 0xFFB00u
#define FLASH_WDS_END 0xFFB80u

#endif
