/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 * See LICENSE.
 */

#include "io.h"

#include "blackbox.h"
#include "flash.h"
#include "vectors.h"

#define WDT_TCSR_HEARTBEAT (WDT_TCSR_ENABLE | WDT_TCSR_RESERVED_ONES | WDT_TCSR_CKS_512)

static void wdt_stop_and_clear(void)
{
    const uint8_t inherited = r8(WDT_TCSR_READ);
    const uint8_t stopped = (uint8_t)((inherited & (WDT_TCSR_WATCHDOG | WDT_TCSR_CKS_MASK)) | WDT_TCSR_RESERVED_ONES);
    w16(WDT_TCSR_TCNT_WRITE, (uint16_t)(WDT_TCSR_KEY | stopped));

    if ((r8(WDT_RSTCSR_READ) & WDT_RSTCSR_WOVF) != 0u)
    {
        w16(WDT_RSTCSR_WRITE, WDT_RSTCSR_FLAG_KEY);
    }
    w16(WDT_TCSR_TCNT_WRITE, WDT_TCNT_KEY);
}

static void wdt_init(void)
{
    wdt_stop_and_clear();
    w16(WDT_RSTCSR_WRITE, (uint16_t)(WDT_RSTCSR_CONFIG_KEY | WDT_RSTCSR_POWER_ON_RESET | WDT_RSTCSR_RESERVED_ONES));
    w16(WDT_TCSR_TCNT_WRITE, (uint16_t)(WDT_TCSR_KEY | WDT_TCSR_HEARTBEAT));
}

static void wdt_arm_reset(void)
{
    wdt_stop_and_clear();
    w16(WDT_RSTCSR_WRITE, (uint16_t)(WDT_RSTCSR_CONFIG_KEY | WDT_RSTCSR_RESET_ENABLE | WDT_RSTCSR_POWER_ON_RESET |
                                     WDT_RSTCSR_RESERVED_ONES));
    w16(WDT_TCSR_TCNT_WRITE,
        (uint16_t)(WDT_TCSR_KEY | WDT_TCSR_WATCHDOG | WDT_TCSR_ENABLE | WDT_TCSR_RESERVED_ONES | WDT_TCSR_SLOWEST));
}

void wdt_service(void)
{
    if ((r8(WDT_TCSR_READ) & WDT_TCSR_OVF) != 0u)
    {
        w16(WDT_TCSR_TCNT_WRITE, (uint16_t)(WDT_TCSR_KEY | WDT_TCSR_HEARTBEAT));
        w16(HEARTBEAT_PORT, (uint16_t)(r16(HEARTBEAT_PORT) ^ HEARTBEAT_BIT));
        bb_wdt_tick();
    }
}

__attribute__((unused)) static int can_rx(uint8_t out[8])
{
    if (!(r16(HCAN_RXPR) & MB14_BIT))
    {
        return 0;
    }
    if (r16(HCAN_UMSR) & MB14_BIT)
    {
        w16(HCAN_UMSR, MB14_BIT);
        w16(HCAN_RXPR, MB14_BIT);
        return -1;
    }
    uint8_t dlc = (uint8_t)(r8(HCAN_MB14_DLC) & 0x0F);
    for (int i = 0; i < 8; i++)
    {
        out[i] = r8(HCAN_MB14_DATA + (unsigned)i);
    }
    w16(HCAN_RXPR, MB14_BIT);
    return (dlc == 8) ? 1 : 0;
}

#define CAN_TX_CONFIRM_POLLS 8000000u

static void can_clear_tx_ack(void)
{
#ifdef SBL_SIM
    w16(HCAN_TXACK, 0);
#else
    w16(HCAN_TXACK, MB15_BIT);
#endif
}

static void can_start_tx(const uint8_t in[8])
{
    can_clear_tx_ack();
    for (int i = 0; i < 8; i++)
    {
        w8(HCAN_MB15_DATA + (unsigned)i, in[i]);
    }
    w16(HCAN_TXPR, MB15_BIT);
#ifdef SBL_SIM
    w16(HCAN_TXPR, 0);
    w16(HCAN_TXACK, MB15_BIT);
#endif
}

static void can_tx(const uint8_t in[8])
{
    while (r16(HCAN_TXPR) & MB15_BIT)
    {
        wdt_service();
    }
    can_start_tx(in);
}

static void can_wait_tx_ack(void)
{
    while (!(r16(HCAN_TXACK) & MB15_BIT))
    {
        wdt_service();
    }
    can_clear_tx_ack();
}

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

static void isotp_send_sf(const uint8_t* data, int n)
{
    uint8_t f[8] = {0};
    f[0] = (uint8_t)(n & 0x0F);
    for (int i = 0; i < n && i < 7; i++)
    {
        f[1 + i] = data[i];
    }
    can_tx(f);
}

/* ------------------------------------------------------------------ *
 * ISO-TP TX, segmented. Only the read service needs this: every other  *
 * response the loader sends fits in one frame.                         *
 *                                                                      *
 * First Frame, then wait for the host's Flow Control, then Consecutive *
 * Frames. BS is honoured (another FC is awaited after that many CFs);  *
 * STmin is not, because can_tx already waits for the mailbox to        *
 * arbitrate, which paces us at the bus rate. A host that asks us to    *
 * wait is a host that is not ready, and BS covers that.                *
 * ------------------------------------------------------------------ */
static int isotp_send(const uint8_t* data, int n)
{
    if (n <= 7)
    {
        isotp_send_sf(data, n);
        return 0;
    }
    if (n > 0x0FFF)
    {
        return -1; /* a 12-bit length is all a First Frame carries */
    }

    uint8_t f[8];
    f[0] = (uint8_t)(0x10u | ((unsigned)n >> 8));
    f[1] = (uint8_t)n;
    for (int i = 0; i < 6; i++)
    {
        f[2 + i] = data[i];
    }
    can_tx(f);

    uint8_t block = 0; /* CFs still allowed before the next Flow Control */
    int idx = 6;
    uint8_t sn = 1;
    while (idx < n)
    {
        if (block == 0)
        {
            uint8_t fc[8];
            while (can_rx(fc) != 1)
            {
                wdt_service();
            }
            if ((fc[0] >> 4) != 0x3)
            {
                return -1; /* expected Flow Control */
            }
            if ((fc[0] & 0x0F) == 2)
            {
                return -1; /* abort */
            }
            while ((fc[0] & 0x0F) == 1) /* wait: ask again */
            {
                while (can_rx(fc) != 1)
                {
                    wdt_service();
                }
            }
            block = fc[1] ? fc[1] : 0xFF; /* BS 0 means send the rest */
        }

        f[0] = (uint8_t)(0x20u | (sn & 0x0Fu));
        for (int i = 0; i < 7; i++)
        {
            f[1 + i] = (idx + i) < n ? data[idx + i] : 0;
        }
        can_tx(f);
        idx += 7;
        sn++;
        if (block != 0xFF)
        {
            block--;
        }
        wdt_service();
    }
    return 0;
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

static void send_ack(uint8_t resp_sid)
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

#define NRC_BUSY 0x78u
#define NRC_PROG_FAIL 0x72u
#define NRC_NOT_COMPLETE 0x79u
#define NRC_BAD_START 0x75u
#define NRC_BAD_MODE 0x66u
#define NRC_EXCEPTION 0x67u
#define NRC_OUT_OF_RANGE 0x31u
#define NRC_WRONG_BSC 0x73u
#define NRC_BAD_SUM 0x74u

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
        return (uint8_t)rc;
    }
    return NRC_PROG_FAIL;
}

static void send_nrc_word(uint8_t nrc, uint32_t s)
{
    const uint8_t f[7] = {0x7F, 0x36, nrc, (uint8_t)(s >> 24), (uint8_t)(s >> 16), (uint8_t)(s >> 8), (uint8_t)s};
    isotp_send_sf(f, 7);
}

static void send_flash_failure(int rc)
{
    const uint32_t s =
        (rc == FLASH_ERR_PROG_INIT || rc == FLASH_ERR_ERASE_INIT) ? g_flash_init_status : g_flash_op_status;
    bb_phase(BB_PHASE_FAILED);
    send_nrc_word(flash_failure_nrc(rc), s);
}

static int isotp_recv(uint8_t* buf, int buflen)
{
#ifdef SBL_SIM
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

    if (type == 0)
    {
        int len = f[0] & 0x0F;
        for (int i = 0; i < len && i < buflen; i++)
        {
            buf[i] = f[1 + i];
        }
        return len;
    }
    if (type == 1)
    {
        int total = ((f[0] & 0x0F) << 8) | f[1];
        int idx = 0;
        for (int i = 0; i < 6 && idx < buflen; i++)
        {
            buf[idx++] = f[2 + i];
        }
        const uint8_t fc[8] = {0x30, 0x00, 0x00, 0, 0, 0, 0, 0};
        can_tx(fc);
        uint8_t sn = 1;
        while (idx < total)
        {
            while (can_rx(f) != 1)
            {
                wdt_service();
            }
            if ((f[0] >> 4) != 0x2)
            {
                return -1;
            }
            (void)sn;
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

static void postmortem_serve(int live) __attribute__((noreturn));

static void halt(void) __attribute__((noreturn));
static void halt(void)
{
    flash_shutdown();
    postmortem_serve(1);
}

extern const uint8_t vec_stubs[];
#define VEC_UNIQUE 64u

void vectors_install(void)
{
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
    const int fatal = vec >= 4u && vec <= 63u && vec != 11u;
    if (!fatal)
    {
        return;
    }
    flash_shutdown();
    bb_phase(BB_PHASE_FATAL);
    const uint8_t f[7] = {0x7F,       0x36, NRC_EXCEPTION, (uint8_t)vec, (uint8_t)(pc >> 16), (uint8_t)(pc >> 8),
                          (uint8_t)pc};
    isotp_send_sf(f, 7);
    halt();
}

static void reset_into_new_firmware(void) __attribute__((noreturn));
static void reset_into_new_firmware(void)
{
    can_wait_tx_ack();
    wdt_arm_reset();
    for (;;)
    {
    }
}

#define SBL_PROTO_SEQ 0x53455132u

volatile const uint32_t g_sbl_params[4] __attribute__((used)) = {
    0x4E435342u,
    FLASH_CAL_START,
    0u,
    SBL_PROTO_SEQ,
};

#define SBL_MODE_FULL 0u
#define SBL_MODE_PROBE 1u

#define SBL_MODE_ERASE 2u

#define SBL_MODE_POSTMORTEM 3u

/* Mode 4, "read": serve the flash back over CAN and touch nothing.
 *
 * The stock 23 ReadMemoryByAddress handler is what makes a full read take
 * three and a half minutes. Measured on the bench (2026-09-03, read trace of
 * 07:22): 208 ms per 1 KB block, of which only 40 ms is bus time -- the other
 * 168 ms is the ECU's own handler, which also answers 7F 23 78 (busy) to every
 * request before it delivers. It refuses anything larger than 0x400 with
 * 7F 23 31, so the whole megabyte goes in 1024 of those.
 *
 * Flash is memory-mapped at 0 on this part, so from in here a block is a memcpy
 * and the only cost left is the bus. Same request shape as the stock service,
 * so the host needs no new code:
 *   23 <a3 a2 a1 a0> <l1 l0>  ->  63 <data>      (multi-frame, up to 0xFF0)
 *   37                        ->  77, then reset back into the firmware
 *
 * Reads only: no FWE, no routine download, no erase, no program. The worst a
 * failure here can do is leave the loader sitting in RAM, which a power cycle
 * clears.
 */
#define SBL_MODE_READ 4u

#define READ_MAX 0x0FF0u

static void read_serve(void) __attribute__((noreturn));
static void read_serve(void)
{
    static uint8_t buf[8 + READ_MAX];

    send_ack(0x76); /* the final upload frame's positive response */

    for (;;)
    {
        const int n = isotp_recv(buf, (int)sizeof(buf));
        if (n < 1)
        {
            continue;
        }
        const uint8_t sid = buf[0];

        if (sid == 0x23)
        {
            if (n < 7)
            {
                send_nrc(0x23, 0x13u); /* incorrectMessageLength */
                continue;
            }
            const uint32_t addr = ((uint32_t)buf[1] << 24) | ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 8) | buf[4];
            const uint32_t len = ((uint32_t)buf[5] << 8) | buf[6];
            if (len == 0u || len > READ_MAX || addr > FLASH_END || (addr + len) > FLASH_END)
            {
                send_nrc(0x23, NRC_OUT_OF_RANGE);
                continue;
            }
            buf[0] = 0x63;
            for (uint32_t i = 0; i < len; ++i)
            {
                buf[1 + i] = flash_r8(addr + i);
                if ((i & 0xFFu) == 0u)
                {
                    wdt_service();
                }
            }
            if (isotp_send(buf, (int)len + 1) != 0)
            {
                /* The host stopped listening mid-message; wait for its next
                 * request rather than guessing what it wanted. */
                continue;
            }
        }
        else if (sid == 0x37)
        {
            bb_phase(BB_PHASE_DONE);
            send_ack(0x77);
            reset_into_new_firmware(); /* nothing was written; this just reboots */
        }
        else
        {
            send_nrc(sid, 0x11); /* serviceNotSupported */
        }
    }
}

static void postmortem_serve(int live)
{
    static uint8_t req[16];
    if (!live)
    {
        send_ack(0x76);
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
            const uint8_t resp[6] = {0x62,      (uint8_t)idx, (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8),
                                     (uint8_t)w};
            isotp_send_sf(resp, 6);
        }
        else if (sid == 0x37)
        {
            if (live)
            {
                send_nrc(0x37, NRC_NOT_COMPLETE);
                continue;
            }
            bb_phase(BB_PHASE_DONE);
            send_ack(0x77);
            reset_into_new_firmware();
        }
        else
        {
            send_nrc(sid, 0x11);
        }
    }
}

void sbl_main(void) __attribute__((noreturn));
void sbl_main(void)
{
    bb_init();

    w32(BSC_EC00, 0x00000000u);
    w32(BSC_EC04, 0x00001FFFu);
    w16(BSC_EC08, 0x00E8u);
    wdt_init();
    bb_phase(BB_PHASE_WDT_BSC);

    vectors_install();

    const uint32_t mode = g_sbl_params[2];
    if (mode == SBL_MODE_POSTMORTEM)
    {
        postmortem_serve(0);
    }
    if (mode == SBL_MODE_READ)
    {
        read_serve(); /* reads only: no FWE, no erase; never returns */
    }
    if (mode != SBL_MODE_FULL && mode != SBL_MODE_PROBE && mode != SBL_MODE_ERASE)
    {
        bb_phase(BB_PHASE_FAILED);
        send_nrc(0x36, NRC_BAD_MODE);
        halt();
    }

    {
        const int rc = flash_init();
        if (rc != 0)
        {
            send_flash_failure(rc);
            halt();
        }
    }

    const uint32_t start = g_sbl_params[1];

    int start_ok = 0;
    if (mode == SBL_MODE_PROBE)
    {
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

    if (mode != SBL_MODE_PROBE)
    {
        for (int i = 0; i < FLASH_NUM_ERASE_BLOCKS; i++)
        {
            if (FLASH_ERASE_BLOCKS[i].base < start)
            {
                continue;
            }
            bb_set(BB_W_ADDR, FLASH_ERASE_BLOCKS[i].base);
            if (send_nrc_confirmed(0x36, NRC_BUSY) != 0)
            {
                bb_phase(BB_PHASE_FAILED);
                halt();
            }
            bb_phase(BB_PHASE_ERASE_78);
            const int erase_rc = flash_erase_block(FLASH_ERASE_BLOCKS[i].base);
            if (erase_rc != 0)
            {
                send_flash_failure(erase_rc);
                halt();
            }
        }
    }
    if (mode == SBL_MODE_ERASE)
    {
        flash_shutdown();
    }
    bb_phase(BB_PHASE_ERASE_DONE);
    send_ack(0x76);

    uint32_t dest = start;
    uint8_t last_bsc = 0;
#define PDU_HDR 6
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

        if (sid == 0x37)
        {
            const int complete = (mode == SBL_MODE_ERASE)   ? 1
                                 : (mode == SBL_MODE_PROBE) ? (dest > start)
                                                            : (dest >= FLASH_END);
            if (complete)
            {
                flash_shutdown();
                bb_phase(BB_PHASE_DONE);
                send_ack(0x77);
                if (mode == SBL_MODE_ERASE)
                {
                    can_wait_tx_ack();
                    halt();
                }
                reset_into_new_firmware();
            }
            bb_phase(BB_PHASE_FAILED);
            send_nrc(0x37, NRC_NOT_COMPLETE);
            halt();
        }

        if (sid == 0x36)
        {
            const int datalen = n - PDU_HDR;
            if (datalen <= 0 || datalen > 0x400 || ((uint32_t)datalen & (FLASH_UNIT - 1u)) != 0u ||
                (dest + (uint32_t)datalen) > FLASH_END)
            {
                send_nrc(0x36, NRC_PROG_FAIL);
                continue;
            }
            const uint8_t bsc = pdu[1];
            if (bsc == last_bsc)
            {
                const uint8_t ack[2] = {0x76, bsc};
                isotp_send_sf(ack, 2);
                continue;
            }
            if (bsc != (uint8_t)(last_bsc + 1u))
            {
                send_nrc_word(NRC_WRONG_BSC, (uint8_t)(last_bsc + 1u));
                continue;
            }
            {
                const uint32_t* w = (const uint32_t*)&pdu[PDU_HDR];
                uint32_t sum = 0;
                for (int i = 0; i < datalen / 4; ++i)
                {
                    sum += w[i];
                }
                const uint32_t sent =
                    ((uint32_t)pdu[2] << 24) | ((uint32_t)pdu[3] << 16) | ((uint32_t)pdu[4] << 8) | pdu[5];
                if (sum != sent)
                {
                    send_nrc_word(NRC_BAD_SUM, sum);
                    continue;
                }
            }
            int flash_rc = 0;
            for (int off = 0; off < datalen; off += (int)FLASH_UNIT)
            {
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
                send_flash_failure(flash_rc);
                halt();
            }
            last_bsc = bsc;
            const uint8_t ack[2] = {0x76, bsc};
            isotp_send_sf(ack, 2);
        }
        else
        {
            send_nrc(sid, 0x11);
        }
    }
}
