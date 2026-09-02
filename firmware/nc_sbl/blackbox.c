/*
 * blackbox.c — see blackbox.h. The live record is kept in .bss and mirrored to
 * two fixed RAM addresses on every change, so a hang or watchdog reset at any
 * point leaves the last committed phase readable after the re-upload.
 */

#include "blackbox.h"

#include "io.h"

extern void wdt_service(void);

/* Just below the loader image, and low RAM above the F-ZTAT download slots.
 * IO() keeps them real on hardware and inside the sim's scratch window. */
#define BB_PRIMARY IO(0xFFFF7FC0u)
#define BB_MIRROR IO(0xFFFF1FC0u)

static uint32_t g_cur[BB_WORDS];
static uint32_t g_prev[BB_PREV_WORDS];

static uint32_t checksum_of(const uint32_t* w)
{
    uint32_t x = 0xA5A5A5A5u;
    for (int i = 0; i < BB_W_CHECK; i++)
    {
        x ^= w[i];
    }
    return x;
}

static int load_copy(uint32_t base, uint32_t* out)
{
    for (int i = 0; i < BB_WORDS; i++)
    {
        out[i] = r32(base + 4u * (uint32_t)i);
    }
    return out[BB_W_MAGIC] == BB_MAGIC && out[BB_W_CHECK] == checksum_of(out);
}

static void store_copy(uint32_t base, const uint32_t* w)
{
    for (int i = 0; i < BB_WORDS; i++)
    {
        w32(base + 4u * (uint32_t)i, w[i]);
    }
}

static void commit(void)
{
    g_cur[BB_W_CHECK] = checksum_of(g_cur);
    store_copy(BB_PRIMARY, g_cur);
    store_copy(BB_MIRROR, g_cur);
}

void bb_init(void)
{
    /* The reset/flash registers as the loader found them. RSTCSR.WOVF is the one
     * bit that says "a watchdog reset happened since power-on"; wdt_init clears
     * it moments later, so it has to be captured here. */
    const uint32_t snapshot = ((uint32_t)r8(WDT_RSTCSR_READ) << 24) | ((uint32_t)r8(WDT_TCSR_READ) << 16) |
                              ((uint32_t)r8(FCCS) << 8) | (uint32_t)r8(FTDAR);

    uint32_t tmp[BB_WORDS];
    uint32_t source = BB_SOURCE_NONE;
    if (load_copy(BB_PRIMARY, tmp))
    {
        source = BB_SOURCE_PRIMARY;
    }
    else if (load_copy(BB_MIRROR, tmp))
    {
        source = BB_SOURCE_MIRROR;
    }
    for (int i = 0; i < BB_WORDS; i++)
    {
        g_prev[i] = source ? tmp[i] : 0;
    }
    g_prev[BB_PREV_SNAPSHOT] = snapshot;
    g_prev[BB_PREV_SOURCE] = source;

    g_cur[BB_W_MAGIC] = BB_MAGIC;
    g_cur[BB_W_PHASE] = BB_PHASE_ENTRY;
    g_cur[BB_W_ADDR] = 0;
    g_cur[BB_W_FUBRA] = 0;
    g_cur[BB_W_VECTOR] = BB_NO_VECTOR;
    g_cur[BB_W_EXC_COUNT] = 0;
    g_cur[BB_W_EXC_PC] = 0;
    g_cur[BB_W_FPFR] = 0;
    g_cur[BB_W_WDT_TICKS] = 0;
    commit();
}

void bb_set(int word, uint32_t value)
{
    if (word > BB_W_MAGIC && word < BB_W_CHECK)
    {
        g_cur[word] = value;
        commit();
    }
}

void bb_phase(uint32_t phase)
{
    bb_set(BB_W_PHASE, phase);
}

void bb_fubra_kick(void)
{
    g_cur[BB_W_FUBRA]++;
    commit();
    wdt_service();
}

void bb_wdt_tick(void)
{
    g_cur[BB_W_WDT_TICKS]++;
    commit();
}

void bb_record_exception(uint32_t vec, uint32_t pc)
{
    g_cur[BB_W_VECTOR] = vec;
    g_cur[BB_W_EXC_COUNT]++;
    g_cur[BB_W_EXC_PC] = pc;
    commit();
}

uint32_t bb_word(uint32_t idx, int live)
{
    if (idx >= BB_PREV_WORDS)
    {
        return 0u;
    }
    if (!live)
    {
        return g_prev[idx];
    }
    if (idx < BB_WORDS)
    {
        return g_cur[idx];
    }
    return idx == BB_PREV_SOURCE ? BB_SOURCE_LIVE : g_prev[idx];
}
