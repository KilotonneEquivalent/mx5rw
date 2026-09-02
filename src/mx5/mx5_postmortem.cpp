/// @file mx5_postmortem.cpp
/// @see mx5_postmortem.h — decoders only; the exchange lives in Mx5Writer::post_mortem.

#include "mx5/mx5_postmortem.h"

#include <cctype>
#include <cstdio>
#include <vector>

namespace canmatik::mx5
{

namespace
{

std::string fmt(const char* f, uint32_t a, uint32_t b = 0)
{
    char buf[96];
    std::snprintf(buf, sizeof(buf), f, a, b);
    return buf;
}

/// The hex bytes cansdk appends as "[data: b3 b2 b1 b0]"; empty when absent.
std::vector<uint8_t> data_bytes(const std::string& err)
{
    std::vector<uint8_t> out;
    const std::size_t at = err.find("[data:");
    if (at == std::string::npos)
    {
        return out;
    }
    for (std::size_t i = at + 6; i < err.size() && err[i] != ']'; ++i)
    {
        if (std::isxdigit(static_cast<unsigned char>(err[i])) && i + 1 < err.size() &&
            std::isxdigit(static_cast<unsigned char>(err[i + 1])))
        {
            out.push_back(static_cast<uint8_t>(std::stoul(err.substr(i, 2), nullptr, 16)));
            ++i;
        }
    }
    return out;
}

/// Where a 32-bit PC falls on the SH7058, as the operator wants to read it.
std::string locate_pc(uint32_t pc, std::size_t sbl_size)
{
    constexpr uint32_t kSblBase = 0xFFFF8000;
    if (pc < 0x00100000)
    {
        return fmt(" (flash 0x%05X — code fetched from the flash being erased/programmed, HM §23.8.2)", pc);
    }
    if (pc >= 0xFFFF0000 && pc < 0xFFFF0800)
    {
        return " (inside the on-chip PROGRAM routine, RAM slot 0xFFFF0000)";
    }
    if (pc >= 0xFFFF0800 && pc < 0xFFFF1000)
    {
        return " (inside the on-chip ERASE routine, RAM slot 0xFFFF0800)";
    }
    if (pc >= kSblBase && sbl_size != 0 && pc < kSblBase + sbl_size)
    {
        return fmt(" (loader code: nc_sbl.bin offset +0x%X — objdump the ELF)", pc - kSblBase);
    }
    if (pc >= kSblBase && pc < 0xFFFFC000)
    {
        return " (loader RAM above the image: .bss/stack — a jump through a bad pointer)";
    }
    if (pc >= 0xFFFF0000)
    {
        return " (on-chip RAM)";
    }
    return " (UNMAPPED — a wild jump)";
}

} // namespace

const char* ecu_state_name(EcuState s)
{
    switch (s)
    {
    case EcuState::Unknown:
        return "unknown";
    case EcuState::Silent:
        return "silent — nothing answers (hung, dead, or off)";
    case EcuState::SblParked:
        return "our loader is parked after a failure and still answering";
    case EcuState::SblStreaming:
        return "our loader is alive and still waiting for data (it did not fail)";
    case EcuState::Bootloader:
        return "the boot ROM answers — the loader is gone (reset from outside, or crashed)";
    case EcuState::Application:
        return "the application firmware answers — the PCM runs normally (the loader is gone; "
               "a previous run completed, or nothing was ever written)";
    }
    return "?";
}

const char* bb_phase_name(uint32_t phase)
{
    switch (phase)
    {
    case 0x01: return "ENTRY: sbl_main entered";
    case 0x02: return "WDT_BSC: bus controller written, WDT running as the 3.28 ms heartbeat clock";
    case 0x03: return "VBR_RAM: RAM vector table installed";
    case 0x04: return "FLASH_INIT: flash_init entered";
    case 0x05: return "FWE_OK: FCCS.FWE reflected the gate";
    case 0x06: return "PROG_DL: program routine downloaded (DPFR 0)";
    case 0x07: return "PROG_INIT_OK: program routine init accepted";
    case 0x08: return "ERASE_DL: erase routine downloaded (DPFR 0)";
    case 0x09: return "ERASE_INIT_OK: erase routine init accepted";
    case 0x0A: return "READY: flash_init returned 0";
    case 0x10: return "ERASE_78: 7F 36 78 confirmed on the bus for this block";
    case 0x11: return "ERASE_FWE: FWE re-checked before the erase call";
    case 0x12: return "ERASE_CALL: inside the on-chip erase routine";
    case 0x13: return "ERASE_RET: erase routine returned";
    case 0x14: return "ERASE_VERIFIED: block read back blank";
    case 0x15: return "ERASE_DONE: all blocks erased, 76 sent";
    case 0x20: return "PROG_CALL: inside the on-chip program routine";
    case 0x21: return "PROG_RET: program routine returned";
    case 0x30: return "FAILED: negative response sent, loader parked";
    case 0x31: return "DONE: 77 sent";
    case 0xEE: return "FATAL: CPU exception (see vector/PC)";
    default: return "(unknown phase)";
    }
}

const char* sh2_vector_name(uint32_t v)
{
    switch (v)
    {
    case 0: return "power-on reset PC";
    case 1: return "power-on reset SP";
    case 2: return "manual reset PC";
    case 3: return "manual reset SP";
    case 4: return "general illegal instruction";
    case 6: return "slot illegal instruction (illegal op in a delay slot)";
    case 9: return "CPU address error (misaligned or unmapped access)";
    case 10: return "DMAC address error";
    case 11: return "NMI";
    case 12: return "user break";
    case 13: return "H-UDI";
    default: break;
    }
    if (v >= 32 && v <= 63)
    {
        return "TRAPA (software trap)";
    }
    if (v >= 64)
    {
        return "peripheral interrupt (vectors 64+ share one stub; SR masks them, so this is spurious)";
    }
    return "reserved vector";
}

std::string describe_fpfr_bits(uint32_t word)
{
    struct Bit
    {
        uint32_t mask;
        const char* meaning;
    };
    static const Bit kBits[] = {
        {0x40, "MD: FWE pin low or FLER set when the routine was called"},
        {0x20, "EE: the block/unit could not be erased or programmed (execution error)"},
        {0x10, "FK: FKEY was not 0x5A"},
        {0x08, "EB: invalid erase-block number"},
        {0x04, "WD/BR: program data source in flash, or bad user-branch address"},
        {0x02, "WA/FQ: destination not 128-aligned or not flash, or bad frequency"},
        {0x01, "SF: summary failure"},
    };
    std::string out;
    for (const Bit& b : kBits)
    {
        if (word & b.mask)
        {
            out += "\n    " + std::string(b.meaning);
        }
    }
    if (word & ~0x7Fu)
    {
        out += "\n    (bits above 6 are not defined by the manual)";
    }
    return out;
}

std::string describe_fztat_status(const std::string& err)
{
    // The loader's exception report (0x67), read-back failure (0x68), sequence
    // error (0x73) and block-checksum mismatch (0x74) are also 4 data bytes; none
    // is an FPFR.
    for (const char* other : {"NRC 0x67", "NRC 0x68", "NRC 0x73", "NRC 0x74"})
    {
        if (err.find(other) != std::string::npos)
        {
            return {};
        }
    }
    const std::vector<uint8_t> d = data_bytes(err);
    if (d.size() != 4)
    {
        return {};
    }
    const uint32_t word = (uint32_t(d[0]) << 24) | (uint32_t(d[1]) << 16) | (uint32_t(d[2]) << 8) | d[3];
    std::string out = fmt("F-ZTAT routine status (FPFR) 0x%08X:", word);
    if (word == 0)
    {
        return out + " 0 (the routine itself reported success)";
    }
    return out + describe_fpfr_bits(word);
}

std::string describe_sbl_exception(const std::string& err, std::size_t sbl_size)
{
    if (err.find("NRC 0x67") == std::string::npos)
    {
        return {};
    }
    const std::vector<uint8_t> d = data_bytes(err);
    if (d.size() != 4)
    {
        return "the loader reported a fatal CPU exception (NRC 0x67) but the vector/PC bytes are missing";
    }
    const uint32_t vec = d[0];
    const uint32_t pc24 = (uint32_t(d[1]) << 16) | (uint32_t(d[2]) << 8) | d[3];
    // The loader sends the low 24 bits; the top byte is 0xFF for RAM (0xFFxxxx
    // low bytes) and 0x00 for flash.
    const uint32_t pc = (pc24 >= 0xFF0000) ? (0xFF000000u | pc24) : pc24;
    std::string out = "the loader took a FATAL CPU exception and parked itself:";
    out += fmt("\n    vector %u: ", vec) + sh2_vector_name(vec);
    out += fmt("\n    PC 0x%08X", pc) + locate_pc(pc, sbl_size);
    out += "\n    (the loader's RAM vector table caught it, so this was NOT fetched from the flash being erased)";
    return out;
}

std::string describe_sbl_verify_failure(const std::string& err)
{
    if (err.find("NRC 0x68") == std::string::npos)
    {
        return {};
    }
    const std::vector<uint8_t> d = data_bytes(err);
    if (d.size() != 4)
    {
        return "the loader read back a programmed unit and it did not match (NRC 0x68) but the address bytes are missing";
    }
    const uint32_t addr = (uint32_t(d[0]) << 24) | (uint32_t(d[1]) << 16) | (uint32_t(d[2]) << 8) | d[3];
    std::string out = "the loader read back a programmed 128-byte unit and it did NOT match what was sent:";
    out += fmt("\n    first mismatch at flash 0x%06X", addr);
    out += "\n    (the F-ZTAT program routine reported success; the loader parked itself, the block was not acknowledged)";
    return out;
}

std::string describe_post_mortem(const PostMortem& pm, std::size_t sbl_size)
{
    std::string out = std::string("ECU state: ") + ecu_state_name(pm.state);
    if (!pm.ok)
    {
        if (!pm.error.empty())
        {
            out += "\n" + pm.error;
        }
        return out;
    }
    const uint32_t* w = pm.words;

    // Entry snapshot first: it is the one thing that says "watchdog" vs "hang".
    const uint32_t snap = w[kBbSnapshot];
    const uint32_t rstcsr = (snap >> 24) & 0xFF, tcsr = (snap >> 16) & 0xFF, fccs = (snap >> 8) & 0xFF,
                   ftdar = snap & 0xFF;
    out += fmt("\nregisters at loader entry: RSTCSR 0x%02X TCSR 0x%02X", rstcsr, tcsr) +
           fmt(" FCCS 0x%02X FTDAR 0x%02X", fccs, ftdar);
    if (pm.state == EcuState::Application)
    {
        out += (rstcsr & 0x80) ? "\n  RSTCSR.WOVF = 1: a watchdog reset since power-on (the loader's own reboot, or the "
                                 "previous run's)"
                               : "\n  RSTCSR.WOVF = 0 — not evidence here: the application firmware re-initialised "
                                 "the WDT (and clears WOVF) before this loader ran";
    }
    else if (pm.state == EcuState::Bootloader)
    {
        out += (rstcsr & 0x80) ? "\n  RSTCSR.WOVF = 1: the WATCHDOG RESET the PCM since power-on — the previous run hung "
                                 "(stopped servicing the WDT) rather than faulting"
                               : "\n  RSTCSR.WOVF = 0 — not evidence: the boot ROM's start-up clears it (bench, "
                                 "2026-09-02), so a watchdog reset would show 0 here too";
    }
    if (rstcsr & 0x40)
    {
        out += "\n  RSTCSR.RSTE = 1 (WDT overflow resets the chip)";
    }
    if (rstcsr & 0x20)
    {
        out += "\n  RSTCSR.RSTS = 1 (manual-reset flavour)";
    }
    if (tcsr & 0x80)
    {
        out += "\n  TCSR.OVF = 1 (a WDT overflow is flagged)";
    }
    out += std::string("\n  TCSR: ") + ((tcsr & 0x40) ? "watchdog mode" : "interval-timer mode") + ", " +
           ((tcsr & 0x20) ? "running" : "stopped") + fmt(", CKS %u", tcsr & 0x07);
    out += std::string("\n  FCCS: FWE ") + ((fccs & 0x80) ? "1" : "0") + ", FLER " + ((fccs & 0x10) ? "1 (FLASH ERROR latched)" : "0") +
           ", SCO " + ((fccs & 0x01) ? "1" : "0");
    if (ftdar & 0x80)
    {
        out += "\n  FTDAR.TDER = 1 (a download was refused for a bad address)";
    }

    if (!pm.have_record)
    {
        out += "\nno black-box record found in RAM";
        out += (pm.state == EcuState::Bootloader || pm.state == EcuState::Application)
                   ? " — neither copy validated: RAM was cleared (power cycle?), the boot ROM overwrote both "
                     "copies, or the previous loader predates the recorder"
                   : "";
        return out;
    }

    switch (w[kBbSource])
    {
    case kBbSourceLive:
        out += "\nrecord: the parked loader's own (live)";
        break;
    case kBbSourcePrimary:
        out += "\nrecord: previous run, primary copy (0xFFFF7FC0) validated";
        break;
    case kBbSourceMirror:
        out += "\nrecord: previous run, primary copy was damaged; mirror (0xFFFF1FC0) validated";
        break;
    default:
        out += "\nrecord: (source unknown)";
        break;
    }
    out += fmt("\nlast phase reached: 0x%02X ", w[kBbPhase]) + bb_phase_name(w[kBbPhase]);
    out += fmt("\nworking address:    0x%06X", w[kBbAddr]);
    switch (w[kBbPhase])
    {
    case 0x10:
    case 0x11:
    case 0x12:
    case 0x13:
    case 0x14:
        out += " (erase block base)";
        break;
    case 0x20:
    case 0x21:
        out += " (program destination)";
        break;
    default:
        break;
    }
    out += fmt("\nF-ZTAT user-branch callbacks: %u", w[kBbFubra]);
    if (w[kBbPhase] == 0x12 || w[kBbPhase] == 0x20)
    {
        out += (w[kBbFubra] == 0)
                   ? "\n  the on-chip routine never called back: it stalled (or never ran) inside the erase/program"
                   : "\n  the on-chip routine WAS calling back, then the run ended inside it: the routine stopped "
                     "calling back (stuck), or the chip was reset from elsewhere";
    }
    // Word 8 counts the loader's 3.28 ms WDT overflows, each one a toggle of the
    // external-supervisor heartbeat pin (F738 bit 15): a run-time clock.
    const uint32_t run_ms = (w[kBbHeartbeat] * kHeartbeatTickUs) / 1000u;
    out += fmt("\nheartbeat ticks (3.28 ms): %u", w[kBbHeartbeat]) +
           fmt(" — about %u.%u s of loader run time", run_ms / 1000u, (run_ms % 1000u) / 100u);
    if (w[kBbHeartbeat] == 0 && w[kBbFubra] != 0)
    {
        out += "\n  ZERO ticks with callbacks seen: the heartbeat pin was never toggled — a loader that does that is "
               "reset by the external supervisor about 1.5 s in (see docs/postmortem.md)";
    }
    if (w[kBbVector] != kBbNoVector)
    {
        out += fmt("\nexceptions: %u, last vector %u: ", w[kBbExcCount], w[kBbVector]) + sh2_vector_name(w[kBbVector]);
        out += fmt("\n  last exception PC 0x%08X", w[kBbExcPc]) + locate_pc(w[kBbExcPc], sbl_size);
    }
    else
    {
        out += "\nexceptions: none";
    }
    if (w[kBbPhase] == 0x13 || w[kBbPhase] == 0x21 || w[kBbPhase] == 0x30)
    {
        out += fmt("\nlast FPFR: 0x%08X", w[kBbFpfr]);
        out += (w[kBbFpfr] == 0) ? " (routine reported success)" : describe_fpfr_bits(w[kBbFpfr]);
    }
    return out;
}

} // namespace canmatik::mx5
