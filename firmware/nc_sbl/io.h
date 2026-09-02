/*
 * io.h — MMIO helpers and the SH7058 register/mailbox map the SBL touches.
 *
 * All addresses are FACT from the captured-loader disassembly, documented in
 * docs/mx5-sbl-comms-anatomy.md (§2 WDT, §3 HCAN2) and
 * docs/mx5-flash-loader-anatomy.md (§3 F-ZTAT). Register *names* are inference
 * from behaviour. We inherit the boot ROM's live HCAN2 config, so there is NO
 * controller init here — only pending-register pokes and mailbox data copies.
 *
 * SIMULATOR SUPPORT: the loader really lives at 0xFFFF8000 in the SH7058 on-chip
 * (P4) region, which the generic GNU SH sim models as control space, not RAM.
 * For headless validation we build a `-DSBL_SIM` variant linked low; the IO()
 * macro then redirects the whole 0xFFFF_xxxx MMIO block to a low RAM scratch
 * area the sim maps (offsets preserved, only the base moves). This validates the
 * code's control flow — not the real peripherals, which belong to the bench.
 */
#ifndef NC_SBL_IO_H
#define NC_SBL_IO_H

#include <stdint.h>

/* ---- volatile MMIO (big-endian SH-2E) ---- */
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

/* On real hardware IO(a)==a. Under -DSBL_SIM the on-chip 0xFFFF_xxxx block is
 * remapped to 0x0003_xxxx (low RAM the simulator maps). */
#ifdef SBL_SIM
#define IO(a) (uint32_t)(((a) & 0x0000FFFFu) | 0x00030000u)
#else
#define IO(a) (uint32_t)(a)
#endif

/* ---- HCAN2 (inherited config) — evidence addrs in comments ---- */
#define HCAN_RXPR IO(0xFFFFD042u)      /* Rx pending;  bit MB14_BIT set = frame in MB14   (0xFFFF82DE) */
#define HCAN_UMSR IO(0xFFFFD05Au)      /* unread/overrun; bit MB14_BIT = overrun on MB14   (0xFFFF82E8) */
#define HCAN_TXPR IO(0xFFFFD022u)      /* Tx request; hardware clears it during arbitration (0xFFFF8330) */
#define HCAN_TXACK IO(0xFFFFD032u)     /* Tx ack (w1c); write MB15_BIT before loading data  (0xFFFF833A) */
#define HCAN_MB14_DLC IO(0xFFFFD2C5u)  /* mailbox14 base(0xFFFFD2C0)+5; DLC = low nibble    (0xFFFF9408) */
#define HCAN_MB14_DATA IO(0xFFFFD2C8u) /* mailbox14 data[0..7]                              (0xFFFF8304) */
#define HCAN_MB15_DATA IO(0xFFFFD2E8u) /* mailbox15 data[0..7]                              (0xFFFF833C) */

#define MB14_BIT 0x4000u /* mailbox 14 = RX (request ID, inherited) */
#define MB15_BIT 0x8000u /* mailbox 15 = TX (response ID + DLC 8, inherited) */

/* ---- Watchdog timer (SH7058 hardware manual, section 13.2.4). ----
 * TCSR is read as a byte at EC10, but TCSR and TCNT are both written as words
 * to EC10: upper-byte key A5 selects TCSR, key 5A selects TCNT.  RSTCSR is read
 * at EC13 and written as a keyed word at EC12. */
#define WDT_TCSR_READ IO(0xFFFFEC10u)
#define WDT_TCSR_TCNT_WRITE IO(0xFFFFEC10u)
#define WDT_RSTCSR_WRITE IO(0xFFFFEC12u)
#define WDT_RSTCSR_READ IO(0xFFFFEC13u)

#define WDT_TCSR_KEY 0xA500u
#define WDT_TCNT_KEY 0x5A00u
#define WDT_RSTCSR_FLAG_KEY 0xA500u
#define WDT_RSTCSR_CONFIG_KEY 0x5A00u

#define WDT_TCSR_OVF 0x80u      /* overflow flag (interval mode); read 1, write 0 to clear */
#define WDT_TCSR_WATCHDOG 0x40u /* WT/IT: 1 = watchdog (reset) mode, 0 = interval timer */
#define WDT_TCSR_ENABLE 0x20u
#define WDT_TCSR_RESERVED_ONES 0x18u
#define WDT_TCSR_CKS_MASK 0x07u
#define WDT_TCSR_SLOWEST 0x07u /* phi/8192: 52.4 ms overflow at phi = 40 MHz */
#define WDT_TCSR_CKS_512 0x04u /* phi/512: 3.28 ms overflow at phi = 40 MHz — the boot ROM's setting */

/* ---- External watchdog heartbeat (bench + live ROM, 2026-09-02). ----
 * The boot ROM's WDT service (ROM 0x04C4 / 0x11F4) and the Denso loader's
 * (0xFFFF8388) do the same thing on every TCSR overflow: write A5 3C (clear
 * OVF, interval timer, CKS 4) and XOR bit 15 of the 16-bit port register at
 * F738. That pin feeds an external supervisor: a loader that stops toggling
 * it is reset from outside about 1.5 s later, with no WOVF, no exception and
 * no trace in the black box — exactly how the first two destructive writes
 * died (docs/postmortem.md). TCNT is never written by either; it free-runs
 * so that OVF comes every 3.28 ms. */
#define HEARTBEAT_PORT IO(0xFFFFF738u)
#define HEARTBEAT_BIT 0x8000u
#define HEARTBEAT_TICK_US 3277u /* 256 counts * 512 / 40 MHz */

#define WDT_RSTCSR_WOVF 0x80u
#define WDT_RSTCSR_RESET_ENABLE 0x40u
#define WDT_RSTCSR_POWER_ON_RESET 0x00u
#define WDT_RSTCSR_RESERVED_ONES 0x1Fu

/* ---- Entry bus/clock (BSC) setup the working Denso SBL performs at 0xFFFF8000
 * before touching flash, captured from romdrop's tap log (see
 * docs/mx5-sbl-comms-anatomy.md section 2). Our clean-room loader skipped these,
 * a candidate cause of flash_init() returning 0x72 on the car (GitHub #25). The
 * values are the ones the proven loader writes on this exact ECU. ---- */
#define BSC_EC00 IO(0xFFFFEC00u)
#define BSC_EC04 IO(0xFFFFEC04u)
#define BSC_EC08 IO(0xFFFFEC08u)

/* ---- SH7058 F-ZTAT flash controller (docs/mx5-flash-loader-anatomy.md §3) ---- */
#define FCCS IO(0xFFFFE800u)  /* flash code control/status; SCO bit triggers routine download */
#define FPCS IO(0xFFFFE801u)  /* program-program select (1 = download program routine) */
#define FECS IO(0xFFFFE802u)  /* erase select (1 = download erase routine) */
#define FKEY IO(0xFFFFE804u)  /* key register: 0xA5 enables download, 0x00 locks */
#define FTDAR IO(0xFFFFE806u) /* transfer destination selector (which RAM area the routine lands in) */

#define FKEY_UNLOCK 0xA5u
#define FCCS_FWE 0x80u  /* sampled FWE pin is high: hardware write protection released */
#define FCCS_FLER 0x10u /* flash error-protection state; cleared only by reset/standby */
#define FCCS_SCO 0x01u  /* start the controller's routine download */
#define FPEFEQ_40MHZ 0x0FA0u /* flash operating frequency, 0.01 MHz units => 40.00 MHz */

/* Downloaded on-chip routines land here (the controller places them); called via jsr. */
#define RAM_PROGRAM_ROUTINE 0xFFFF0020u
#define RAM_ERASE_ROUTINE 0xFFFF0820u
#define FLASH_PARAM_BLOCK 0xFFFF8388u /* param block (R5) passed to the routines */

/* ---- On-chip flash/ROM is memory-mapped at 0x00000000 on the SH7058. ---- */
static inline uint8_t flash_r8(uint32_t a)
{
    return *(volatile uint8_t*)(uintptr_t)a;
}
#define FLASH_END 0x00100000u    /* 1 MiB */
#define FLASH_CAL_START 0x2000u  /* calibration/code region the write path targets */

#endif /* NC_SBL_IO_H */
