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
 *   2. Then receive calibration `36` TransferData blocks (0x400 bytes, multi-frame
 *      ISO-TP). Program each into flash at a self-kept running pointer (init
 *      0x2000, +0x80 per 128-byte unit — the request carries no address). Answer
 *      `76` per block, `7F 36 72` on program failure.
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

#include "flash.h"

/* ------------------------------------------------------------------ *
 * Watchdog — service or be reset. Non-static: flash.c passes it to    *
 * the F-ZTAT routines as the R5 kick callback during long ops.        *
 * ------------------------------------------------------------------ */
void wdt_service(void)
{
    w16(WDT_WTCSR, WDT_SERVICE);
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

/* Transmit one 8-byte frame on mailbox 15. ID/DLC are inherited — never set. */
static void can_tx(const uint8_t in[8])
{
    while (r16(HCAN_TXPR) & MB15_BIT) /* previous TX still pending */
    {
        wdt_service();
    }
    w16(HCAN_TXACK, MB15_BIT); /* clear prior ack */
    for (int i = 0; i < 8; i++)
    {
        w8(HCAN_MB15_DATA + (unsigned)i, in[i]);
    }
    w16(HCAN_TXPR, MB15_BIT); /* trigger send */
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

static void send_ack(uint8_t resp_sid) /* e.g. 0x76 / 0x77 */
{
    isotp_send_sf(&resp_sid, 1);
}

static void send_nrc(uint8_t sid, uint8_t nrc)
{
    uint8_t b[3] = {0x7F, sid, nrc};
    isotp_send_sf(b, 3);
}

#define NRC_BUSY 0x78u         /* requestCorrectlyReceived-ResponsePending */
#define NRC_PROG_FAIL 0x72u    /* generalProgrammingFailure */
#define NRC_NOT_COMPLETE 0x79u /* our "transfer not complete" */
#define NRC_BAD_START 0x75u    /* our: the patched start parameter is not usable */

/* ------------------------------------------------------------------ *
 * ISO-TP RX — reassemble one message (SF, or FF + CFs) into buf.      *
 * Returns the message length, or -1 on error. On a First Frame it     *
 * sends Flow Control (30 00 00 = ClearToSend, BS 0, STmin 0).         *
 * ------------------------------------------------------------------ */
static int isotp_recv(uint8_t* buf, int buflen)
{
#ifdef SBL_SIM
    /* Sim: the CAN mailbox has no input, so a real reassembly would block. Feed
     * a scripted sequence instead — one 0x36 TransferData block (0x400 bytes),
     * then a 0x37 RequestTransferExit — so the state machine below is validated
     * end to end. The reassembly logic itself is ISO-TP-standard; validate it on
     * the bench / host-side, not here. */
    static int call = 0;
    if (call++ == 0)
    {
        buf[0] = 0x36;
        int total = 0x401;
        for (int i = 1; i < total && i < buflen; i++)
        {
            buf[i] = 0;
        }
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
static void halt(void)
{
    for (;;)
    {
        wdt_service();
    }
}

/* Reset the ECU into the firmware we just wrote (GitHub #16).
 *
 * No register writes and nothing to mis-configure: the boot ROM leaves the
 * watchdog in RESET mode -- that is exactly why omitting the service resets us
 * mid-operation (docs/mx5-sbl-comms-anatomy.md section 2, "If we omit WDT
 * servicing we will be reset mid-read"). So the reset is simply to stop petting
 * it and let it bite.
 *
 * The 0x77 has to reach the host first, or a good write looks like a failed one.
 * can_tx() only triggers the send, so wait for mailbox 15 to drain -- servicing
 * the watchdog while we wait -- with a bound so a stuck transmitter cannot spin
 * us forever. If it never drains we fall through and reset anyway, which is no
 * worse than the halt this replaces.
 *
 * Only ever called after a SUCCESSFUL transfer-exit. A failed write still halts:
 * rebooting into a half-written firmware is worse than sitting still. */
static void reset_into_new_firmware(void) __attribute__((noreturn));
static void reset_into_new_firmware(void)
{
    for (uint32_t spin = 0; spin < 2000000u; spin++)
    {
        if (!(r16(HCAN_TXPR) & MB15_BIT))
        {
            break; /* the response has left the mailbox */
        }
        wdt_service();
    }
    for (;;)
    {
        /* deliberately NOT servicing the watchdog */
    }
}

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
volatile const uint32_t g_sbl_params[3] __attribute__((used)) = {
    0x4E435342u, /* 'NCSB' */
    FLASH_CAL_START,
    0u, /* mode: 0 = erase + program to end of flash, 1 = probe (see below) */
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

void sbl_main(void) __attribute__((noreturn));
void sbl_main(void)
{
    /* 0. Bus/clock (BSC) setup the working Denso loader does at entry, before it
     *    ever touches flash. Our loader skipped straight to flash_init() and got
     *    0x72 back on the car; the proven loader performs these three writes plus
     *    a WTCSR bit-0 clear first (GitHub #25, docs/mx5-sbl-comms-anatomy.md
     *    section 2). Replicated verbatim from the captured working sequence. */
    w32(BSC_EC00, 0x00000000u);
    w32(BSC_EC04, 0x00001FFFu);
    w16(BSC_EC08, 0x00E8u);
    w16(WDT_WTCSR, (uint16_t)(r16(WDT_WTCSR) & 0xFFFEu));

    /* 1. Download the F-ZTAT program + erase routines into RAM. Report WHICH step
     *    failed rather than a catch-all, so one probe run on the car identifies
     *    it (GitHub #25). */
    {
        const int rc = flash_init();
        if (rc != 0)
        {
            if (rc == FLASH_ERR_PROG_INIT || rc == FLASH_ERR_ERASE_INIT)
            {
                /* The download landed but the routine refused its init. Put its
                 * ACTUAL R0 on the wire (all 4 bytes) so the trace shows exactly
                 * why, instead of a bare 0x72 (GitHub #25). A 7-byte single frame:
                 * 7F 36 <nrc> <b3 b2 b1 b0 of g_flash_init_status>. */
                const uint32_t s = g_flash_init_status;
                const uint8_t f[7] = {0x7F,
                                      0x36,
                                      (uint8_t)rc,
                                      (uint8_t)(s >> 24),
                                      (uint8_t)(s >> 16),
                                      (uint8_t)(s >> 8),
                                      (uint8_t)s};
                isotp_send_sf(f, 7);
            }
            else
            {
                send_nrc(0x36, (uint8_t)rc);
            }
            halt();
        }
    }

    /* 2. Work out where this flash starts, and refuse anything that is not one
     *    of the 14 erase-block bases. Erasing from a misaligned start would wipe
     *    a block the host is not going to rewrite. */
    const uint32_t start = g_sbl_params[1];
    const uint32_t mode = g_sbl_params[2];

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
        for (int i = 0; i < FLASH_NUM_ERASE_BASES; i++)
        {
            if (FLASH_ERASE_BASES[i] == start)
            {
                start_ok = 1;
                break;
            }
        }
    }
    if (!start_ok)
    {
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
        for (int i = 0; i < FLASH_NUM_ERASE_BASES; i++)
        {
            if (FLASH_ERASE_BASES[i] < start)
            {
                continue; /* keep what we are not rewriting */
            }
            send_nrc(0x36, NRC_BUSY); /* 7F 36 78 */
            if (flash_erase_block(FLASH_ERASE_BASES[i]) != 0)
            {
                send_nrc(0x36, NRC_PROG_FAIL);
                halt();
            }
        }
    }
    /* Probe mode sends no 78 cadence: there is nothing to wait for. */
    send_ack(0x76); /* erase complete (or, in probe mode, simply ready) */

    /* 4. Receive + program calibration blocks until RequestTransferExit. The
     *    destination is a running pointer (no address in the request), matching
     *    the stock loader: start at `start`, +0x80 per 128-byte unit. */
    uint32_t dest = start;
    static uint8_t pdu[0x401 + 16];

    for (;;)
    {
        int n = isotp_recv(pdu, sizeof(pdu));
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
                send_ack(0x77);
                reset_into_new_firmware(); /* #16: reboot rather than making the operator do it */
            }
            send_nrc(0x37, NRC_NOT_COMPLETE); /* stream did not cover the region */
            halt();                           /* a partial write must NOT reboot */
        }

        if (sid == 0x36) /* TransferData */
        {
            const int datalen = n - 1;
            if (datalen <= 0 || (dest + (uint32_t)datalen) > FLASH_END)
            {
                send_nrc(0x36, NRC_PROG_FAIL);
                continue;
            }
            /* Program the block in 128-byte units. datalen is normally 0x400; a
             * short final block is padded by the host to a 128-byte multiple. */
            int ok = 1;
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
                if (flash_program_128(dest, &pdu[1 + off]) != 0)
                {
                    ok = 0;
                    break;
                }
                dest += FLASH_UNIT;
                wdt_service();
            }
            if (!ok)
            {
                send_nrc(0x36, NRC_PROG_FAIL);
                halt();
            }
            send_ack(0x76); /* block programmed */
        }
        else
        {
            send_nrc(sid, 0x11); /* serviceNotSupported */
        }
    }
}
