/*
 * flash_map.c — SH7058 flash block address to FEBS selector mapping.
 *
 * The downloaded erase routine takes the EB number in R4. It does not take the
 * memory-mapped address used by the rest of the loader. Keeping this conversion
 * pure and explicit makes the destructive ABI independently testable.
 */

#include "flash.h"

const FlashEraseBlock FLASH_ERASE_BLOCKS[FLASH_NUM_ERASE_BLOCKS] = {
    {0x002000, 2},  {0x003000, 3},  {0x004000, 4},  {0x005000, 5},  {0x006000, 6},
    {0x007000, 7},  {0x008000, 8},  {0x020000, 9},  {0x040000, 10}, {0x060000, 11},
    {0x080000, 12}, {0x0A0000, 13}, {0x0C0000, 14}, {0x0E0000, 15},
};

int flash_erase_febs(uint32_t block_base, uint32_t* febs)
{
    if (!febs)
    {
        return -1;
    }
    for (int i = 0; i < FLASH_NUM_ERASE_BLOCKS; ++i)
    {
        if (FLASH_ERASE_BLOCKS[i].base == block_base)
        {
            *febs = FLASH_ERASE_BLOCKS[i].febs;
            return 0;
        }
    }
    return -1;
}
