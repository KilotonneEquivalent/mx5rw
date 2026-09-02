/*
 * NC write-SBL (Secondary Boot Loader) — SH7058 / SH-2E, big-endian.
 *
 * Clean-room. Uploaded to on-chip RAM at 0xFFFF8000 via the stock 34/36 download;
 * the PCM jumps to offset 0 once the 6 boot-block frames land, and THIS code then
 * drives the flash write. Ships no Denso/romdrop bytes. Facts behind every
 * register/address:
 *   docs/mx5-sbl-comms-anatomy.md    (entry/init, inherited HCAN2, ISO-TP shape)
 *   docs/mx5-fztat-api.md            (F-ZTAT erase/program — flash.c)
 *   specs/016-nc-flash-loader/
 *
 * Flow (matches romdrop's proven write, docs §comms 4b):
 *   1. On entry: download the F-ZTAT routines, then ERASE the 14 calibration
 *      blocks (0x2000..0x100000), answering `7F 36 78` (busy) before each block
 *      and `76` when done. That `76` is the response the host is waiting on for
 *      the final boot-block frame — the read-SBL's fatal omission (it just spun,
 *      so block 6 got `72`). A write loader that erases fits the handshake.
 *   2. Then receive calibration `36 <bsc> <sum32>` TransferData blocks (0x400
 *      bytes, multi-frame ISO-TP). Program each into flash at a self-kept running
 *      pointer (init 0x2000, +0x80 per 128-byte unit — the request carries no
 *      address), read it back, answer `76 <bsc>` per block, `7F 36 <nrc>` on
 *      failure. The block sequence counter makes a replayed block harmless and
 *      the checksum catches a stale payload (SBL_PROTO_SEQ).
 *   3. On `37` RequestTransferExit: if the whole region was covered, `77`, else
 *      `7F 37 79`.
 *
 * Responses are all short (1-3 bytes) single frames; only RX needs multi-frame
 * reassembly. IDs 0x7E0->0x7E8 inherited.
 *
 * DESTRUCTIVE. Bench-validate with a recovery image staged; see the open
 * questions in docs/mx5-fztat-api.md §8 (FWE assertion, the +0x10/+0x20 entry
 * contract) before trusting it on a real ECU.
 */

#include "io.h"

#include "blackbox.h"
#include "flash.h"
#include "vectors.h"

/* ------------------------------------------------------------------ *
 * Watchdog. Non-static: flash.c passes wdt_service to the F-ZTAT      *
 * routines as the R5 kick callback during long ops.                   *
 *                                                                     *
 * The on-chip WDT is NOT what keeps this PCM alive. The boot ROM      *
 * (ROM 0x0708, 0x04C4, 0x11F4) and the Denso loader (0xFFFF8388) run  *
 * it as a free-running 3.28 ms INTERVAL TIMER (A5 3C: WT/IT 0, TME 1, *
 * CKS 4, RSTE 0) and use its overflow as a clock: on every OVF they   *
 * clear the flag and XOR bit 15 of port F738 — the feed of an         *
 * external supervisor. Stop toggling that pin and the supervisor      *
 * resets the chip from outside about 1.5 s later: no WOVF, no         *
 * exception, nothing in the black box. That is how the first two      *
 * destructive writes of 2026-09-02 died, ~460 user-branch callbacks   *
 * into the erase of block 0x2000 (docs/postmortem.md).                *
 *                                                                     *
 * So wdt_service mimics the boot ROM's routine exactly: TCNT is never *
 * reset (that would stop OVF from ever coming and silence the         *
 * heartbeat), OVF is only cleared, the pin toggles once per overflow  *
 * and the black box counts the ticks (word 8 = run time / 3.28 ms).   *
 * The F-ZTAT routines call this via the user branch often enough for  *
 * Denso, so they do for us. Watchdog (reset) mode is armed only when  *
 * we WANT a reset (reset_into_new_firmware).                          *
 * ------------------------------------------------------------------ */
#define WDT_TCSR_HEARTBEAT (WDT_TCSR_ENABLE | WDT_TCSR_RESERVED_ONES | WDT_TCSR_CKS_512) /* 0x3C */

static void wdt_stop_and_clear(void)
{
    /* The manual requires the timer to be stopped before changing its mode or
     * clock. Preserve those fields for the stop write. */
    const uint8_t inherited = r8(WDT_TCSR_READ);
    const uint8_t stopped =
        (uint8_t)((inherited & (WDT_TCSR_WATCHDOG | WDT_TCSR_CKS_MASK)) | WDT_TCSR_RESERVED_ONES);
    w16(WDT_TCSR_TCNT_WRITE, (uint16_t)(WDT_TCSR_KEY | stopped));

    if ((r8(WDT_RSTCSR_READ) & WDT_RSTCSR_WOVF) != 0u)
    {
        w16(WDT_RSTCSR_WRITE, WDT_RSTCSR_FLAG_KEY); /* clear WOVF after reading it */
    }
    w16(WDT_TCSR_TCNT_WRITE, WDT_TCNT_KEY); /* TCNT = 0 */
}

static void wdt_init(void)
{
    /* Same registers the boot ROM's start-up writes (ROM 0x0708): RSTCSR 5A 1F
     * (no reset on overflow), TCNT 0, TCSR A5 3C. The inherited state should
     * already be this; writing it makes the loader independent of it. */
    wdt_stop_and_clear();
    w16(WDT_RSTCSR_WRITE,
        (uint16_t)(WDT_RSTCSR_CONFIG_KEY | WDT_RSTCSR_POWER_ON_RESET | WDT_RSTCSR_RESERVED_ONES));
    w16(WDT_TCSR_TCNT_WRITE, (uint16_t)(WDT_TCSR_KEY | WDT_TCSR_HEARTBEAT));
}

/* Switch to watchdog (reset) mode and never kick again: the chip resets in
 * about 52 ms. The only deliberate reset the loader performs. */
static void wdt_arm_reset(void)
{
    wdt_stop_and_clear();
    w16(WDT_RSTCSR_WRITE,
        (uint16_t)(WDT_RSTCSR_CONFIG_KEY | WDT_RSTCSR_RESET_ENABLE | WDT_RSTCSR_POWER_ON_RESET |
                   WDT_RSTCSR_RESERVED_ONES));
    w16(WDT_TCSR_TCNT_WRITE,
        (uint16_t)(WDT_TCSR_KEY | WDT_TCSR_WATCHDOG | WDT_TCSR_ENABLE | WDT_TCSR_RESERVED_ONES |
                   WDT_TCSR_SLOWEST));
}

void wdt_service(void)
{
    /* Byte-for-byte what the boot ROM does at 0x04C4. Do NOT reset TCNT here:
     * the overflow IS the heartbeat clock. */
    if ((r8(WDT_TCSR_READ) & WDT_TCSR_OVF) != 0u)
    {
        w16(WDT_TCSR_TCNT_WRITE, (uint16_t)(WDT_TCSR_KEY | WDT_TCSR_HEARTBEAT)); /* clear OVF */
        w16(HEARTBEAT_PORT, (uint16_t)(r16(HEARTBEAT_PORT) ^ HEARTBEAT_BIT));
        bb_wdt_tick();
    }
}

/* ------------------------------------------------------------------ *
 * CAN — HCAN2, mailbox 14 = RX, mailbox 15 = TX. Config inherited.    *
 * ------------------------------------------------------------------ */

/* Returns 1 = full 8-byte frame captured into out[], 0 = nothing, -1 = overrun.
 * (maybe_unused: the SBL_SIM build stubs isotp_recv, which is its only caller.) */
__attribute__((unused)) static int can_rx(uint8_t out[8])
{
    if (!(r16(HCAN_RXPR) & MB14_BIT))
    {
        return 0; /* no message pending */
    }
    if (r16(HCAN_UMSR) & MB14_BIT)
    {                             /* overrun on MB14 */
        w16(HCAN_UMSR, MB14_BIT); /* clear overrun */
        w16(HCAN_RXPR, MB14_BIT); /* clear pending, drop */
        return -1;
    }
    uint8_t dlc = (uint8_t)(r8(HCAN_MB14_DLC) & 0x0F);
    for (int i = 0; i < 8; i++)
    {
        out[i] = r8(HCAN_MB14_DATA + (unsigned)i);
    }
    w16(HCAN_RXPR, MB14_BIT); /* clear pending */
    return (dlc == 8) ? 1 : 0;
}

/* At 80 MHz even a one-cycle iteration makes this at least 100 ms; the real
 * volatile HCAN access and watchdog kick make the failure bound longer. A
 * diagnostic CAN frame at the inherited bus rate normally completes in well
 * under 1 ms, so expiry means the response cannot be trusted to reach the host. */
#define CAN_TX_CONFIRM_POLLS 8000000u

static void can_clear_tx_ack(void)
{
#ifdef SBL_SIM
    w16(HCAN_TXACK, 0); /* RAM has no W1C semantics */
#else
    w16(HCAN_TXACK, MB15_BIT);
#endif
}

/* Load and request one frame after the caller has established that TXPR is
 * clear. ID/DLC are inherited — never set. */
static void can_start_tx(const uint8_t in[8])
{
    can_clear_tx_ack();
    for (int i = 0; i < 8; i++)
    {
        w8(HCAN_MB15_DATA + (unsigned)i, in[i]);
    }
    w16(HCAN_TXPR, MB15_BIT); /* trigger send */
#ifdef SBL_SIM
    /* Model an immediately successful controller transmission so simcheck can
     * exercise the state machine past its first response. */
    w16(HCAN_TXPR, 0);
    w16(HCAN_TXACK, MB15_BIT);
#endif
}

/* Transmit one frame with the legacy unbounded readiness wait. Destructive
 * entry uses can_tx_confirmed() below instead. */
static void can_tx(const uint8_t in[8])
{
    while (r16(HCAN_TXPR) & MB15_BIT) /* previous request not yet arbitrated */
    {
        wdt_service();
    }
    can_start_tx(in);
}

/* TXPR is cleared when HCAN internal arbitration accepts the request, before
 * the frame has necessarily reached EOF. TXACK is the hardware's successful
 * transmission indication, so only it is a safe boundary for reset/halt. */
static void can_wait_tx_ack(void)
{
    while (!(r16(HCAN_TXACK) & MB15_BIT))
    {
        wdt_service();
    }
    can_clear_tx_ack();
}

/* Before crossing a destructive boundary, both mailbox readiness and actual
 * successful transmission are bounded prerequisites. TXPR alone is not enough:
 * hardware clears it during internal arbitration, while TXACK is raised after
 * the frame has completed. */
static int can_tx_confirmed(const uint8_t in[8])
{
    uint32_t polls;
    for (polls = 0; polls < CAN_TX_CONFIRM_POLLS; ++polls)
    {
        if (!(r16(HCAN_TXPR) & MB15_BIT))
        {
            break;
        }
        wdt_service();
    }
    if (polls == CAN_TX_CONFIRM_POLLS)
    {
        return -1;
    }

    can_start_tx(in);
    for (polls = 0; polls < CAN_TX_CONFIRM_POLLS; ++polls)
    {
        if ((r16(HCAN_TXACK) & MB15_BIT) != 0u)
        {
            can_clear_tx_ack();
            return 0;
        }
        wdt_service();
    }
    return -1;
}

/* ------------------------------------------------------------------ *
 * ISO-TP TX — responses only, always a single frame (<=7 bytes).      *
 * ------------------------------------------------------------------ */
static void isotp_send_sf(const uint8_t* data, int n)
{
    uint8_t f[8] = {0};
    f[0] = (uint8_t)(n & 0x0F); /* SF PCI = length */
    for (int i = 0; i < n && i < 7; i++)
    {
        f[1 + i] = data[i];
    }
    can_tx(f);
}

static int isotp_send_sf_confirmed(const uint8_t* data, int n)
{
    uint8_t f[8] = {0};
    f[0] = (uint8_t)(n & 0x0F);
    for (int i = 0; i < n && i < 7; i++)
    {
        f[1 + i] = data[i];
    }
    return can_tx_confirmed(f);
}

static void send_ack(uint8_t resp_sid) /* e.g. 0x76 / 0x77 */
{
    isotp_send_sf(&resp_sid, 1);
}

static void send_nrc(uint8_t sid, uint8_t nrc)
{
    uint8_t b[3] = {0x7F, sid, nrc};
    isotp_send_sf(b, 3);
}

static int send_nrc_confirmed(uint8_t sid, uint8_t nrc)
{
    const uint8_t b[3] = {0x7F, sid, nrc};
    return isotp_send_sf_confirmed(b, 3);
}

#define NRC_BUSY 0x78u         /* requestCorrectlyReceived-ResponsePending */
#define NRC_PROG_FAIL 0x72u    /* generalProgrammingFailure */
#define NRC_NOT_COMPLETE 0x79u /* our "transfer not complete" */
#define NRC_BAD_START 0x75u    /* our: the patched start parameter is not usable */
#define NRC_BAD_MODE 0x66u     /* our: the patched loader mode is not 0..3 */
#define NRC_EXCEPTION 0x67u    /* our: fatal CPU exception, `7F 36 67 <vec> <pc23..0>` */
#define NRC_OUT_OF_RANGE 0x31u /* requestOutOfRange (post-mortem word index) */
#define NRC_WRONG_BSC 0x73u    /* wrongBlockSequenceCounter: `7F 36 73 <expected, as a word>` */
#define NRC_BAD_SUM 0x74u      /* our: block checksum mismatch, `7F 36 74 <sum the loader computed>` */

static uint8_t flash_failure_nrc(int rc)
{
    if (rc == FLASH_ERR_FWE_TIMEOUT)
    {
        return FLASH_NRC_FWE_TIMEOUT;
    }
    if (rc == FLASH_ERR_FLER)
    {
        return FLASH_NRC_FLER;
    }
    if (rc == FLASH_ERR_NOT_BLANK)
    {
        return FLASH_NRC_NOT_BLANK;
    }
    if (rc == FLASH_ERR_VERIFY)
    {
        return FLASH_NRC_VERIFY;
    }
    if (rc == FLASH_ERR_PROG_DOWNLOAD || rc == FLASH_ERR_PROG_INIT || rc == FLASH_ERR_ERASE_DOWNLOAD ||
        rc == FLASH_ERR_ERASE_INIT || rc == FLASH_ERR_FTDAR || rc == FLASH_ERR_DEST_RAM)
    {
        return (uint8_t)rc; /* flash_init step codes travel as-is */
    }
    return NRC_PROG_FAIL; /* raw FPFR from erase/program, or a range/map reject */
}

/* Every flash failure goes out as a 7-byte negative response:
 *   7F 36 <nrc> <b3 b2 b1 b0>
 * where the trailing word is the downloaded routine's ACTUAL R0 — the init
 * routine's for a *_INIT failure (GitHub #25), otherwise the erase/program
 * routine's FPFR. A bare 0x72 lost the one thing that tells MD/EE/FK/EB apart on
 * the bench trace; the host already prints trailing NRC bytes verbatim. */
static void send_nrc_word(uint8_t nrc, uint32_t s)
{
    const uint8_t f[7] = {0x7F, 0x36, nrc, (uint8_t)(s >> 24), (uint8_t)(s >> 16), (uint8_t)(s >> 8), (uint8_t)s};
    isotp_send_sf(f, 7);
}

static void send_flash_failure(int rc)
{
    const uint32_t s = (rc == FLASH_ERR_PROG_INIT || rc == FLASH_ERR_ERASE_INIT) ? g_flash_init_status
                                                                                : g_flash_op_status;
    bb_phase(BB_PHASE_FAILED);
    send_nrc_word(flash_failure_nrc(rc), s);
}

/* ------------------------------------------------------------------ *
 * ISO-TP RX — reassemble one message (SF, or FF + CFs) into buf.      *
 * Returns the message length, or -1 on error. On a First Frame it     *
 * sends Flow Control (30 00 00 = ClearToSend, BS 0, STmin 0).         *
 * ------------------------------------------------------------------ */
static int isotp_recv(uint8_t* buf, int buflen)
{
#ifdef SBL_SIM
    /* Sim: the CAN mailbox has no input, so a real reassembly would block. Feed
     * a scripted sequence instead — 0x36 TransferData blocks (bsc, sum, 0x400
     * zero bytes, so the right sum is 0): bsc 1, then bsc 1 again (a replay: must
     * be acknowledged, not programmed), then bsc 3 (out of order: 7F 36 73), then
     * bsc 2 with a wrong sum (7F 36 74), then bsc 2, then a 0x37
     * RequestTransferExit — so the state machine below is validated end to end.
     * The reassembly logic itself is ISO-TP-standard; validate it on the bench /
     * host-side, not here. */
    static const uint8_t script[][2] = {{1, 0}, {1, 0}, {3, 0}, {2, 0x11}, {2, 0}};
    static int call = 0;
    if (call < (int)(sizeof(script) / sizeof(script[0])))
    {
        int total = 0x406;
        for (int i = 0; i < total && i < buflen; i++)
        {
            buf[i] = 0;
        }
        buf[0] = 0x36;
        buf[1] = script[call][0];
        buf[5] = script[call][1];
        call++;
        return total < buflen ? total : buflen;
    }
    buf[0] = 0x37;
    return 1;
#else
    uint8_t f[8];
    while (can_rx(f) != 1)
    {
        wdt_service();
    }
    const int type = f[0] >> 4;

    if (type == 0) /* Single Frame */
    {
        int len = f[0] & 0x0F;
        for (int i = 0; i < len && i < buflen; i++)
        {
            buf[i] = f[1 + i];
        }
        return len;
    }
    if (type == 1) /* First Frame */
    {
        int total = ((f[0] & 0x0F) << 8) | f[1];
        int idx = 0;
        for (int i = 0; i < 6 && idx < buflen; i++)
        {
            buf[idx++] = f[2 + i];
        }
        /* send Flow Control: ClearToSend, send-all, no delay */
        const uint8_t fc[8] = {0x30, 0x00, 0x00, 0, 0, 0, 0, 0};
        can_tx(fc);
        uint8_t sn = 1;
        while (idx < total)
        {
            while (can_rx(f) != 1)
            {
                wdt_service();
            }
            if ((f[0] >> 4) != 0x2) /* expected a Consecutive Frame */
            {
                return -1;
            }
            (void)sn; /* sequence number not enforced (single sender) */
            for (int i = 0; i < 7 && idx < total; i++)
            {
                if (idx < buflen)
                {
                    buf[idx] = f[1 + i];
                }
                idx++;
            }
            sn++;
        }
        return total;
    }
    return -1;
#endif
}

/* ------------------------------------------------------------------ *
 * The write state machine. Entry from start.S; never returns.         *
 * ------------------------------------------------------------------ */
static void postmortem_serve(int live) __attribute__((noreturn));

static void halt(void) __attribute__((noreturn));
static void halt(void)
{
    /* FKEY=0 and FWE low on every failed or intentionally parked path. Then,
     * rather than spinning mute, answer `22 <idx>` with this run's own black-box
     * record: the host can ask WHY without a power cycle, and a parked loader
     * that still talks is distinguishable from one that died. */
    flash_shutdown();
    postmortem_serve(1);
}

/* ------------------------------------------------------------------ *
 * Exceptions — RAM vector table (vectors.S) and the recorder it calls. *
 * ------------------------------------------------------------------ */
extern const uint8_t vec_stubs[]; /* vectors.S: 65 x 8-byte stubs */
#define VEC_UNIQUE 64u                /* stubs 0..63 are per-vector; stub 64 is shared by 64..255 */

void vectors_install(void)
{
    /* Built once, in .bss, so it costs no image bytes; 256 addresses of the
     * stubs in vectors.S. Aligned generously — the table is fetched by the CPU,
     * not by us. */
    static uint32_t vector_table[256] __attribute__((aligned(16)));
    static int built;
    if (!built)
    {
        for (uint32_t i = 0; i < 256u; i++)
        {
            const uint32_t stub = i < VEC_UNIQUE ? i : VEC_UNIQUE;
            vector_table[i] = (uint32_t)(uintptr_t)vec_stubs + 8u * stub;
        }
        built = 1;
    }
    __asm__ volatile("ldc %0, vbr" : : "r"(vector_table) : "memory");
    bb_phase(BB_PHASE_VBR_RAM);
}

void sbl_exception(uint32_t vec, uint32_t pc)
{
    bb_record_exception(vec, pc);
    /* Vectors 4..63 are CPU exceptions and TRAPA (general illegal, slot
     * illegal, CPU/DMA address error, user break, traps): re-executing the
     * faulting instruction would only fault again, so record, report, halt.
     * NMI (11) and the interrupt vectors (64+, all reported as 64 because they
     * share one stub) return — SR masks every interrupt at level 15, so
     * anything arriving there is spurious; it is counted, not fatal. */
    const int fatal = vec >= 4u && vec <= 63u && vec != 11u;
    if (!fatal)
    {
        return;
    }
    flash_shutdown(); /* the on-chip routine, if it was running, is abandoned */
    bb_phase(BB_PHASE_FATAL);
    /* 7F 36 67 <vector> <pc 23..16> <pc 15..8> <pc 7..0>: the PC's top byte is
     * dropped (RAM is 0xFFFFxxxx, flash 0x000xxxxx), the host restores it. */
    const uint8_t f[7] = {0x7F, 0x36, NRC_EXCEPTION, (uint8_t)vec, (uint8_t)(pc >> 16), (uint8_t)(pc >> 8),
                          (uint8_t)pc};
    isotp_send_sf(f, 7);
    halt();
}

/* Reset the ECU into the firmware we just wrote (GitHub #16).
 *
 * The 0x77 has to reach the host first, or a good write looks like a failed one.
 * can_tx() only triggers the send, so wait for TXACK -- servicing the watchdog
 * while we wait -- and only then switch the WDT to reset mode and stop kicking.
 *
 * Only ever called after a SUCCESSFUL transfer-exit. A failed write still halts:
 * rebooting into a half-written firmware is worse than sitting still. */
static void reset_into_new_firmware(void) __attribute__((noreturn));
static void reset_into_new_firmware(void)
{
    can_wait_tx_ack();
    wdt_arm_reset();
    for (;;)
    {
        /* deliberately NOT servicing the watchdog */
    }
}

/* TransferData with a block sequence counter AND a block checksum —
 * `36 <bsc> <sum32> <data>` answered by `76 <bsc>` — instead of the stock
 * loader's raw `36 <data>`.
 *
 * Why: on the 2026-09-02 bench writes (the first that got through the erase)
 * a handful of the 1016 blocks — seven, then five — were programmed with the
 * PREVIOUS block's bytes, all 1024 of them, while the host trace shows it handed
 * the adapter the right data and every block was answered 76. The second run
 * already carried the bsc, and the bsc arrived FRESH in every one of the five
 * bad blocks while the data bytes right behind it in the same first frame were
 * stale: the adapter path swaps the payload under an intact head. So a counter
 * alone cannot see it; the block must carry a checksum of its data. With both:
 *   bsc == the block just programmed  -> replay: answer `76 <bsc>`, program
 *                                        nothing, pointer unchanged;
 *   bsc == the next expected, sum OK  -> program, advance, `76 <bsc>`;
 *   bsc == the next expected, sum bad -> `7F 36 74 <sum computed here>`,
 *                                        nothing programmed, pointer unchanged;
 *   any other bsc                     -> `7F 36 73 <expected>`, pointer unchanged.
 * The host re-sends the same block on a stale echo or a 74 — safe by
 * construction, since a block the loader HAS programmed is acknowledged, never
 * applied again (the reason a raw-stream resend was forbidden, GitHub #12). The
 * sum is the plain 32-bit sum of the block's big-endian words; a 74 carries the
 * sum of what actually arrived, so the host can name the block it recognises.
 * The first block is bsc 1; the counter wraps 0xFF -> 0x00 (ISO 14229). */
#define SBL_PROTO_SEQ 0x53455132u /* 'SEQ2' */

/* Differential-flash parameter (GitHub #15), patched into the blob by the host
 * before upload -- there is no protocol field to carry it, so nc-flash builds a
 * per-start SBL and we patch one. The host finds this by its magic rather than
 * by a fixed offset, so the loader's layout can change without breaking it.
 *
 * `volatile` matters: without it the compiler happily constant-folds a read of
 * a const initialiser and the patched value is ignored. Default is the full
 * region, so an unpatched blob behaves exactly as before.
 *
 * The value is validated below against the erase-base table: a start that is not
 * a real block base would erase the wrong blocks. */
volatile const uint32_t g_sbl_params[4] __attribute__((used)) = {
    0x4E435342u, /* 'NCSB' */
    FLASH_CAL_START,
    0u, /* mode: 0 = erase + program to end of flash, 1 = probe, 2 = erase-only,
         * 3 = post-mortem (see below) */
    SBL_PROTO_SEQ, /* 'SEQ2': TransferData carries a block sequence counter + sum (above).
                    * Not patched; the host reads it to pick the wire format, so
                    * an older blob without it still gets the raw stream. */
};

/* Why every prior upload was rejected 7F 36 72, found by RE'ing the PCM's own
 * 0x36 handler (spec 018): as it copies each block into RAM the handler scans the
 * stream for the 8-byte ASCII marker the ECU keeps at ROM 0x1F68 (NC1 = "*SBL_END").
 * The marker must appear in the LAST upload block and NOWHERE earlier -- a marker
 * seen while blocks remain is refused (0x1C58) exactly as a missing one is (0x1C6E).
 * So it cannot be embedded in the loader code (that lands in an early block); the
 * HOST places it at 0x1540 of the padded 0x1800 upload, in the final block, matching
 * romdrop. See Mx5Writer::place_boot_block_marker and spec 018. */

/* Mode 1, "probe": program a short run at params[1] and DO NOT ERASE ANYTHING.
 *
 * NOR flash programming only clears 1 -> 0, so a region that is already 0xFF can
 * be written without an erase. That makes it possible to exercise the whole
 * chain -- session, security, 34, loader upload, 36 streaming, F-ZTAT program,
 * 37 -- with no erase window at all: the calibration is never at risk, and a
 * failure part-way just leaves bytes that nothing reads.
 *
 * The host is responsible for pointing this at a region that is genuinely erased
 * and outside every checksum range (see Mx5Writer::probe_program). */
#define SBL_MODE_FULL 0u
#define SBL_MODE_PROBE 1u

/* Mode 2, "erase-only": erase the blocks from params[1] up (exactly as a full
 * write would) and then STOP -- answer 77 to RequestTransferExit without receiving
 * or programming any calibration. Its purpose is to validate the F-ZTAT erase path
 * on hardware: after it, a read-back shows the block as 0xFF, which erase-then-
 * restore cannot prove (programming the original bytes back over a FAILED erase is
 * a no-op that reads identical). Destructive -- the erased block's checksums are
 * invalid until it is re-flashed; bench only, recovery staged (spec 018 / #25). */
#define SBL_MODE_ERASE 2u

/* Mode 3, "post-mortem": touch NO flash — no FWE, no download, no erase. Answer
 * the final upload frame with `76` at once, then serve the black box left in RAM
 * by the PREVIOUS run (blackbox.h) until the host is done:
 *   22 <idx>  ->  62 <idx> <b3 b2 b1 b0>   idx 0..8 the record, 9 the entry
 *                                          snapshot, 10 where the record came from
 *   37        ->  77, then a watchdog reset back into the boot ROM
 * so a write that went silent mid-erase can be interrogated over CAN before the
 * operator's next move — a power cycle would erase the only evidence.
 *
 * The same service runs after every halt(), with `live` set: there it reports
 * THIS run's record (source 3) and no 76 is sent, because the loader is parked
 * behind the negative response it already gave. */
#define SBL_MODE_POSTMORTEM 3u

static void postmortem_serve(int live)
{
    static uint8_t req[16];
    if (!live)
    {
        send_ack(0x76); /* the final loader frame's positive response */
    }
    for (;;)
    {
        const int n = isotp_recv(req, (int)sizeof(req));
        if (n < 1)
        {
            send_nrc(0x22, NRC_PROG_FAIL);
            continue;
        }
        const uint8_t sid = req[0];
        if (sid == 0x22)
        {
            const uint32_t idx = n >= 2 ? req[1] : 0xFFu;
            if (idx >= BB_PREV_WORDS)
            {
                send_nrc(0x22, NRC_OUT_OF_RANGE);
                continue;
            }
            const uint32_t w = bb_word(idx, live);
            const uint8_t resp[6] = {0x62, (uint8_t)idx, (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8),
                                     (uint8_t)w};
            isotp_send_sf(resp, 6);
        }
        else if (sid == 0x37)
        {
            if (live)
            {
                /* Parked after a failure: the write is not complete, and a
                 * partial write must not reboot (see the stream loop). */
                send_nrc(0x37, NRC_NOT_COMPLETE);
                continue;
            }
            /* Hand the module back to the boot ROM, which is where recovery
             * (romdrop) expects to find it. Stamp DONE first: the next run's
             * dump then shows a clean 0x31 + WOVF, which is how a mode-3 run
             * on a healthy bench PCM proves the record survives the reset. */
            bb_phase(BB_PHASE_DONE);
            send_ack(0x77);
            reset_into_new_firmware();
        }
        else
        {
            send_nrc(sid, 0x11); /* serviceNotSupported */
        }
    }
}

void sbl_main(void) __attribute__((noreturn));
void sbl_main(void)
{
    /* Flight recorder first: it snapshots the reset/WDT/flash registers and
     * whatever record the previous run left, before anything below can
     * overwrite them. */
    bb_init();

    /* 0. Bus/clock (BSC) setup the working Denso loader does at entry, before it
     *    ever touches flash. Our loader skipped straight to flash_init() and got
     *    0x72 back on the car; follow those writes, then (re)start the WDT as
     *    the 3.28 ms heartbeat clock the boot ROM runs it as (see wdt_init).
     *    From here every wdt_service keeps the external supervisor fed. */
    w32(BSC_EC00, 0x00000000u);
    w32(BSC_EC04, 0x00001FFFu);
    w16(BSC_EC08, 0x00E8u);
    wdt_init();
    bb_phase(BB_PHASE_WDT_BSC);

    /* Exceptions vector through RAM from here on (HM §23.8.2): a fault during
     * erase must not fetch its handler from the flash being erased, and we want
     * it recorded rather than silent. */
    vectors_install();

    /* Validate the host-patched mode before flash_init() raises FWE or downloads
     * either destructive routine. Unknown values must not silently inherit the
     * full-write erase path. */
    const uint32_t mode = g_sbl_params[2];
    if (mode == SBL_MODE_POSTMORTEM)
    {
        postmortem_serve(0); /* never touches flash; never returns */
    }
    if (mode != SBL_MODE_FULL && mode != SBL_MODE_PROBE && mode != SBL_MODE_ERASE)
    {
        bb_phase(BB_PHASE_FAILED);
        send_nrc(0x36, NRC_BAD_MODE);
        halt();
    }

    /* 1. Download the F-ZTAT program + erase routines into RAM. Report WHICH step
     *    failed rather than a catch-all, so one probe run on the car identifies
     *    it (GitHub #25). */
    {
        const int rc = flash_init();
        if (rc != 0)
        {
            send_flash_failure(rc); /* step NRC + the init routine's R0 where there is one */
            halt();
        }
    }

    /* 2. Work out where this flash starts, and refuse anything that is not one
     *    of the 14 erase-block bases. Erasing from a misaligned start would wipe
     *    a block the host is not going to rewrite. */
    const uint32_t start = g_sbl_params[1];

    int start_ok = 0;
    if (mode == SBL_MODE_PROBE)
    {
        /* No erase, so the start need not be a block base -- but it must be a
         * program-unit boundary inside the calibration region, or the F-ZTAT
         * program call would be handed a misaligned destination. */
        start_ok = (start >= FLASH_CAL_START) && (start < FLASH_END) && ((start & (FLASH_UNIT - 1u)) == 0u);
    }
    else
    {
        for (int i = 0; i < FLASH_NUM_ERASE_BLOCKS; i++)
        {
            if (FLASH_ERASE_BLOCKS[i].base == start)
            {
                start_ok = 1;
                break;
            }
        }
    }
    if (!start_ok)
    {
        bb_phase(BB_PHASE_FAILED);
        send_nrc(0x36, NRC_BAD_START);
        halt();
    }

    /* 3. Erase the calibration blocks from `start` up. Answer 78 (busy) before
     *    each so the host keeps waiting; the final 76 is the response to the last
     *    boot-block frame the host is holding on. (78 cadence per erase block is
     *    a bench-confirmable detail — the host must tolerate this many pending
     *    frames.) A differential flash erases fewer blocks, so it also sends
     *    fewer 78s; the host tolerates up to the full count either way. */
    if (mode != SBL_MODE_PROBE)
    {
        for (int i = 0; i < FLASH_NUM_ERASE_BLOCKS; i++)
        {
            if (FLASH_ERASE_BLOCKS[i].base < start)
            {
                continue; /* keep what we are not rewriting */
            }
            /* The host must actually have received responsePending before the
             * opaque Renesas routine can change flash. If the mailbox is stuck
             * or the bus never ACKs, halt here with FWE low and do not enter the
             * next erase call. */
            bb_set(BB_W_ADDR, FLASH_ERASE_BLOCKS[i].base);
            if (send_nrc_confirmed(0x36, NRC_BUSY) != 0) /* 7F 36 78 */
            {
                bb_phase(BB_PHASE_FAILED);
                halt();
            }
            bb_phase(BB_PHASE_ERASE_78);
            const int erase_rc = flash_erase_block(FLASH_ERASE_BLOCKS[i].base);
            if (erase_rc != 0)
            {
                send_flash_failure(erase_rc); /* 7F 36 <nrc> <erase FPFR> */
                halt();
            }
        }
    }
    if (mode == SBL_MODE_ERASE)
    {
        /* No programming follows in erase-only mode; restore both protection
         * layers before waiting for RequestTransferExit. */
        flash_shutdown();
    }
    /* Probe mode sends no 78 cadence: there is nothing to wait for. */
    bb_phase(BB_PHASE_ERASE_DONE);
    send_ack(0x76); /* erase complete (or, in probe mode, simply ready) */

    /* 4. Receive + program calibration blocks until RequestTransferExit. The
     *    destination is a running pointer (no address in the request), matching
     *    the stock loader: start at `start`, +0x80 per 128-byte unit. */
    uint32_t dest = start;
    /* Block sequence counter (SBL_PROTO_SEQ): the bsc of the last block that was
     * programmed. 0 before the first, so bsc 1 is the first expected. */
    uint8_t last_bsc = 0;
    /* The 128-byte program units handed to the F-ZTAT routine (FMPDR) start at
     * pdu[6], after the SID, the bsc and the sum. The manual only asks for
     * MOV.B-accessible RAM, but the checksum below reads the payload as words, so
     * place the SID at raw+2 and the payload lands on a word boundary. */
#define PDU_HDR 6 /* 36 <bsc> <sum32> */
#define PDU_SIZE (PDU_HDR + 0x400 + 16)
    static uint8_t pdu_raw[PDU_SIZE + 4] __attribute__((aligned(4)));
    uint8_t* const pdu = pdu_raw + 2;

    for (;;)
    {
        int n = isotp_recv(pdu, PDU_SIZE);
        if (n < 1)
        {
            send_nrc(0x36, NRC_PROG_FAIL);
            continue;
        }
        const uint8_t sid = pdu[0];

        if (sid == 0x37) /* RequestTransferExit */
        {
            /* A full write must have carried the pointer to the end of flash; a
             * probe only has to have programmed something; an erase-only run is
             * complete the moment the erase loop finished (no program expected). */
            const int complete = (mode == SBL_MODE_ERASE)   ? 1
                                 : (mode == SBL_MODE_PROBE) ? (dest > start)
                                                            : (dest >= FLASH_END);
            if (complete)
            {
                /* End the continuous Renesas FWE-high session before reporting
                 * success or allowing the watchdog to reset into flash. */
                flash_shutdown();
                bb_phase(BB_PHASE_DONE);
                send_ack(0x77);
                if (mode == SBL_MODE_ERASE)
                {
                    /* The erased image is intentionally not bootable. Confirm
                     * the 77 reached the bus, then remain in RAM with WDT kicks
                     * until the operator explicitly power-cycles for recovery. */
                    can_wait_tx_ack();
                    halt();
                }
                reset_into_new_firmware(); /* #16: reboot rather than making the operator do it */
            }
            bb_phase(BB_PHASE_FAILED);
            send_nrc(0x37, NRC_NOT_COMPLETE); /* stream did not cover the region */
            halt();                           /* a partial write must NOT reboot */
        }

        if (sid == 0x36) /* TransferData: 36 <bsc> <sum32> <data> */
        {
            const int datalen = n - PDU_HDR;
            /* pdu has a little slack for protocol bookkeeping, but one program
             * request may carry at most the captured 0x400-byte block.  Reject
             * larger ISO-TP lengths before indexing pdu: isotp_recv deliberately
             * drains an oversized message and returns its wire length even after
             * the receive buffer is full.  A whole flash-program unit is required
             * so the final loop iteration can never read beyond received data. */
            if (datalen <= 0 || datalen > 0x400 ||
                ((uint32_t)datalen & (FLASH_UNIT - 1u)) != 0u ||
                (dest + (uint32_t)datalen) > FLASH_END)
            {
                send_nrc(0x36, NRC_PROG_FAIL);
                continue;
            }
            const uint8_t bsc = pdu[1];
            if (bsc == last_bsc)
            {
                /* The block we already programmed, seen again: a replay on the
                 * way here. Acknowledge with ITS counter and touch nothing — the
                 * host reads the echo, sees it is not the block it sent, and
                 * sends that block again. */
                const uint8_t ack[2] = {0x76, bsc};
                isotp_send_sf(ack, 2);
                continue;
            }
            if (bsc != (uint8_t)(last_bsc + 1u))
            {
                send_nrc_word(NRC_WRONG_BSC, (uint8_t)(last_bsc + 1u));
                continue;
            }
            /* The block's own checksum: what arrived must be what the host sent,
             * not a stale payload under a fresh head (see SBL_PROTO_SEQ). */
            {
                const uint32_t* w = (const uint32_t*)&pdu[PDU_HDR];
                uint32_t sum = 0;
                for (int i = 0; i < datalen / 4; ++i)
                {
                    sum += w[i];
                }
                const uint32_t sent = ((uint32_t)pdu[2] << 24) | ((uint32_t)pdu[3] << 16) |
                                      ((uint32_t)pdu[4] << 8) | pdu[5];
                if (sum != sent)
                {
                    send_nrc_word(NRC_BAD_SUM, sum);
                    continue;
                }
            }
            /* Program the block in 128-byte units. datalen is normally 0x400; a
             * short final block is padded by the host to a 128-byte multiple. */
            int flash_rc = 0;
            for (int off = 0; off < datalen; off += (int)FLASH_UNIT)
            {
                /* Skip the flash-counter/_WDS unit, exactly as the Denso loader
                 * does: it is erased with its block but left 0xFF for the ECU to
                 * re-stamp. The destination pointer still advances, so the rest
                 * of the stream stays aligned. (#22) */
                if (dest >= FLASH_WDS_START && dest < FLASH_WDS_END)
                {
                    dest += FLASH_UNIT;
                    wdt_service();
                    continue;
                }
                flash_rc = flash_program_128(dest, &pdu[PDU_HDR + off]);
                if (flash_rc != 0)
                {
                    break;
                }
                dest += FLASH_UNIT;
                wdt_service();
            }
            if (flash_rc != 0)
            {
                send_flash_failure(flash_rc); /* 7F 36 <nrc> <program FPFR / verify address> */
                halt();
            }
            last_bsc = bsc;
            const uint8_t ack[2] = {0x76, bsc}; /* block programmed and read back */
            isotp_send_sf(ack, 2);
        }
        else
        {
            send_nrc(sid, 0x11); /* serviceNotSupported */
        }
    }
}
