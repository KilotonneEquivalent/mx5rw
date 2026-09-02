/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#ifndef NC_SBL_IO_H
#define NC_SBL_IO_H

#include <stdint.h>

static inline uint8_t r8(uintptr_t a)
{
    return *(volatile uint8_t*)a;
}
static inline uint16_t r16(uintptr_t a)
{
    return *(volatile uint16_t*)a;
}
static inline uint32_t r32(uintptr_t a)
{
    return *(volatile uint32_t*)a;
}
static inline void w8(uintptr_t a, uint8_t v)
{
    *(volatile uint8_t*)a = v;
}
static inline void w16(uintptr_t a, uint16_t v)
{
    *(volatile uint16_t*)a = v;
}
static inline void w32(uintptr_t a, uint32_t v)
{
    *(volatile uint32_t*)a = v;
}

#ifdef SBL_SIM
#define IO(a) (uint32_t)(((a) & 0x0000FFFFu) | 0x00030000u)
#else
#define IO(a) (uint32_t)(a)
#endif

#define HCAN_RXPR IO(0xFFFFD042u)
#define HCAN_UMSR IO(0xFFFFD05Au)
#define HCAN_TXPR IO(0xFFFFD022u)
#define HCAN_TXACK IO(0xFFFFD032u)
#define HCAN_MB14_DLC IO(0xFFFFD2C5u)
#define HCAN_MB14_DATA IO(0xFFFFD2C8u)
#define HCAN_MB15_DATA IO(0xFFFFD2E8u)

#define MB14_BIT 0x4000u
#define MB15_BIT 0x8000u

#define WDT_TCSR_READ IO(0xFFFFEC10u)
#define WDT_TCSR_TCNT_WRITE IO(0xFFFFEC10u)
#define WDT_RSTCSR_WRITE IO(0xFFFFEC12u)
#define WDT_RSTCSR_READ IO(0xFFFFEC13u)

#define WDT_TCSR_KEY 0xA500u
#define WDT_TCNT_KEY 0x5A00u
#define WDT_RSTCSR_FLAG_KEY 0xA500u
#define WDT_RSTCSR_CONFIG_KEY 0x5A00u

#define WDT_TCSR_OVF 0x80u
#define WDT_TCSR_WATCHDOG 0x40u
#define WDT_TCSR_ENABLE 0x20u
#define WDT_TCSR_RESERVED_ONES 0x18u
#define WDT_TCSR_CKS_MASK 0x07u
#define WDT_TCSR_SLOWEST 0x07u
#define WDT_TCSR_CKS_512 0x04u

#define HEARTBEAT_PORT IO(0xFFFFF738u)
#define HEARTBEAT_BIT 0x8000u
#define HEARTBEAT_TICK_US 3277u

#define WDT_RSTCSR_WOVF 0x80u
#define WDT_RSTCSR_RESET_ENABLE 0x40u
#define WDT_RSTCSR_POWER_ON_RESET 0x00u
#define WDT_RSTCSR_RESERVED_ONES 0x1Fu

#define BSC_EC00 IO(0xFFFFEC00u)
#define BSC_EC04 IO(0xFFFFEC04u)
#define BSC_EC08 IO(0xFFFFEC08u)

#define FCCS IO(0xFFFFE800u)
#define FPCS IO(0xFFFFE801u)
#define FECS IO(0xFFFFE802u)
#define FKEY IO(0xFFFFE804u)
#define FTDAR IO(0xFFFFE806u)

#define FKEY_UNLOCK 0xA5u
#define FCCS_FWE 0x80u
#define FCCS_FLER 0x10u
#define FCCS_SCO 0x01u
#define FPEFEQ_40MHZ 0x0FA0u

#define RAM_PROGRAM_ROUTINE 0xFFFF0020u
#define RAM_ERASE_ROUTINE 0xFFFF0820u
#define FLASH_PARAM_BLOCK 0xFFFF8388u

static inline uint8_t flash_r8(uint32_t a)
{
    return *(volatile uint8_t*)(uintptr_t)a;
}
#define FLASH_END 0x00100000u
#define FLASH_CAL_START 0x2000u

#endif
