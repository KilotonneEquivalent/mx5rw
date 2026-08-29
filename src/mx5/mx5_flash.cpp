/// @file mx5_flash.cpp
/// @see mx5_flash.h

#include "mx5/mx5_flash.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "cansdk/uds_client.h"
#include "mx5/mx5_security.h"

namespace canmatik::mx5
{

namespace
{
constexpr uint16_t kBlockSize = 0x400;      ///< romdrop reads/writes in 1 KB blocks.
constexpr uint16_t kFastBlockSize = 0x0FFE; ///< max a single ISO-TP message carries; probed for reads.

// Per-block read resilience (nc-flash parity). A read is idempotent — re-requesting
// an address never changes the ECU — so a block whose response is dropped or
// garbled on a lossy link is simply re-requested. On a clean J2534 link the first
// attempt always succeeds, so these never fire and behaviour is unchanged.
constexpr int kReadBlockRetries = 8;          ///< attempts per block before the read aborts.
constexpr uint32_t kReadRetryBackoffMs = 200; ///< backoff base; grows as base*attempt, capped below.
constexpr uint32_t kReadRetryBackoffMaxMs = 1000;
}

Mx5Flash::Mx5Flash(IChannel& channel, cansdk::IsoTpConfig cfg) : channel_(channel), cfg_(cfg)
{
}

Result<void> Mx5Flash::tester_present()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);
    // Mazda uses 3E 01, not the usual 3E 00.
    if (auto r = uds.request(0x3E, {0x01}); !r)
    {
        return Result<void>::error("TesterPresent: " + r.error());
    }
    return {};
}

Result<int> Mx5Flash::engine_rpm()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);
    // OBD-II mode 01, PID 0x0C. request() returns the bytes after the 0x41
    // response SID, i.e. {PID, A, B}.
    auto r = uds.request(0x01, {0x0C});
    if (!r)
    {
        return Result<int>::error("engine rpm: " + r.error());
    }
    if (r->size() < 3 || (*r)[0] != 0x0C)
    {
        return Result<int>::error("engine rpm: unexpected response");
    }
    const int rpm = (static_cast<int>((*r)[1]) * 256 + static_cast<int>((*r)[2])) / 4;
    return rpm;
}

Result<double> Mx5Flash::battery_voltage()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);
    // OBD-II mode 01, PID 0x42 (control-module voltage). response {PID, A, B},
    // volts = (256*A + B) / 1000.
    auto r = uds.request(0x01, {0x42});
    if (!r)
    {
        return Result<double>::error("battery voltage: " + r.error());
    }
    if (r->size() < 3 || (*r)[0] != 0x42)
    {
        return Result<double>::error("battery voltage: unexpected response");
    }
    return (static_cast<double>((*r)[1]) * 256.0 + static_cast<double>((*r)[2])) / 1000.0;
}

std::string Mx5Flash::ecu_cal_id()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);
    // ReadDataByIdentifier 0xE611 — the ECU's ROM/calibration id, per nc-flash.
    // read_data_by_id returns the payload after the 0x62 SID, i.e. the echoed DID
    // {E6, 11} then the id bytes; strip the two DID bytes and keep the ASCII.
    // Empty return = could not read (Result<std::string> is ill-formed here since
    // the error type is itself std::string).
    auto r = uds.read_data_by_id(0xE611);
    if (!r)
    {
        return {};
    }
    const std::vector<uint8_t>& d = *r;
    const std::size_t off = d.size() >= 2 ? 2 : 0;
    std::string s;
    for (std::size_t i = off; i < d.size(); ++i)
    {
        const uint8_t c = d[i];
        if (c >= 0x20 && c < 0x7F)
        {
            s.push_back(static_cast<char>(c));
        }
    }
    // trim trailing spaces/NULs the ECU may pad with
    while (!s.empty() && (s.back() == ' '))
    {
        s.pop_back();
    }
    return s;
}

Result<void> Mx5Flash::enter_session()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);
    // 10 85 — the Mazda diagnostic/programming session.
    if (auto r = uds.request(0x10, {0x85}); !r)
    {
        return Result<void>::error("session 10 85: " + r.error());
    }
    return {};
}

Result<void> Mx5Flash::unlock()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);

    // 27 01 -> 67 01 <3-byte seed>. UdsClient returns the payload after 0x67,
    // i.e. [level echo][seed...].
    auto seed_resp = uds.request(0x27, {0x01});
    if (!seed_resp)
    {
        return Result<void>::error("requestSeed 27 01: " + seed_resp.error());
    }
    if (seed_resp->size() < 4)
    {
        return Result<void>::error("requestSeed: short seed response");
    }
    const std::vector<uint8_t> seed(seed_resp->begin() + 1, seed_resp->begin() + 4);

    const auto key = nc_seed_to_key({seed[0], seed[1], seed[2]});

    // 27 02 <3-byte key> -> 67 02.
    if (auto r = uds.request(0x27, {0x02, key[0], key[1], key[2]}); !r)
    {
        return Result<void>::error("sendKey 27 02: " + r.error());
    }
    return {};
}

Result<std::vector<uint8_t>> Mx5Flash::read_block(uint32_t address, uint16_t length)
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);

    // 23 <addr:4 big-endian> <len:2 big-endian>. Note: no ALFID byte — this is
    // Mazda's fixed 4+2 layout, not the generic UDS ReadMemoryByAddress form.
    const std::vector<uint8_t> params = {
        static_cast<uint8_t>(address >> 24), static_cast<uint8_t>(address >> 16), static_cast<uint8_t>(address >> 8),
        static_cast<uint8_t>(address),       static_cast<uint8_t>(length >> 8),   static_cast<uint8_t>(length),
    };
    auto r = uds.request(0x23, params);
    if (!r)
    {
        return Result<std::vector<uint8_t>>::error(r.error());
    }
    // Response payload (after the 0x63 echo) is the raw block data.
    if (r->size() != length)
    {
        return Result<std::vector<uint8_t>>::error("read at 0x" + std::to_string(address) + ": expected " +
                                                   std::to_string(length) + " bytes, got " + std::to_string(r->size()));
    }
    return *r;
}

Result<std::vector<uint8_t>> Mx5Flash::read_rom(Progress progress)
{
    if (auto r = tester_present(); !r)
    {
        return Result<std::vector<uint8_t>>::error(r.error());
    }
    if (auto r = enter_session(); !r)
    {
        return Result<std::vector<uint8_t>>::error(r.error());
    }
    if (auto r = unlock(); !r)
    {
        return Result<std::vector<uint8_t>>::error(r.error());
    }

    // Probe whether the ECU honours a larger read block. Some NC PCMs answer a
    // 0x23 up to 0xFFE bytes (one ISO-TP message), which cuts the round-trips
    // ~4x vs 0x400. Reads are idempotent, so a rejected probe (NRC 0x31) costs
    // nothing — fall back to 0x400 (GitHub #13).
    uint16_t blk = kBlockSize;
    if (auto probe = read_block(0, kFastBlockSize); probe && probe->size() == kFastBlockSize)
    {
        blk = kFastBlockSize;
    }

    // Best-effort drain of any frames the adapter buffered from a timed-out read,
    // so a retry never mistakes a late stale frame for its own response.
    const auto drain = [&]()
    {
        for (int i = 0; i < 8 && !channel_.read(0).empty(); ++i)
        {
        }
    };

    std::vector<uint8_t> rom;
    rom.reserve(kNcRomSize);
    for (uint32_t addr = 0; addr < kNcRomSize; addr += blk)
    {
        const uint16_t n = static_cast<uint16_t>(kNcRomSize - addr < blk ? kNcRomSize - addr : blk);
        // Idempotent per-block retry: a dropped/garbled block is re-requested after
        // a short growing backoff and a stale-frame drain. Attempt 1 is the clean
        // path; the rest only ever fire on a genuinely lossy moment.
        auto block = read_block(addr, n);
        for (int attempt = 1; !block && attempt < kReadBlockRetries; ++attempt)
        {
            drain();
            const uint32_t back =
                std::min(kReadRetryBackoffMs * static_cast<uint32_t>(attempt), kReadRetryBackoffMaxMs);
            std::this_thread::sleep_for(std::chrono::milliseconds(back));
            block = read_block(addr, n);
        }
        if (!block)
        {
            char at[16];
            std::snprintf(at, sizeof(at), "0x%05X", addr);
            return Result<std::vector<uint8_t>>::error("read at " + std::string(at) + " failed after " +
                                                       std::to_string(kReadBlockRetries) +
                                                       " attempts: " + block.error());
        }
        rom.insert(rom.end(), block->begin(), block->end());
        if (progress && !progress(rom.size(), kNcRomSize))
        {
            return Result<std::vector<uint8_t>>::error("read cancelled");
        }
    }
    return rom;
}

} // namespace canmatik::mx5
