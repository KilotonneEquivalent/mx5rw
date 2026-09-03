/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
 */

#include "mx5/mx5_flash.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "cansdk/uds_client.h"
#include "mx5/mx5_security.h"
#include "mx5/nc_keygen.h"

namespace canmatik::mx5
{

namespace
{
constexpr uint16_t kBlockSize = 0x400;
constexpr uint16_t kFastBlockSize = 0x0FFE;

constexpr int kReadBlockRetries = 8;
constexpr uint32_t kReadRetryBackoffMs = 200;
constexpr uint32_t kReadRetryBackoffMaxMs = 1000;
} // namespace

Mx5Flash::Mx5Flash(IChannel& channel, cansdk::IsoTpConfig cfg) : channel_(channel), cfg_(cfg)
{
}

Result<void> Mx5Flash::tester_present()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);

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

    static const std::vector<uint8_t> kStockSalt = {0x4D, 0x61, 0x7A, 0x64, 0x41}; // "MazdA"
    std::vector<std::vector<uint8_t>> candidates = salts_;
    if (candidates.empty())
    {
        candidates.push_back({});
    }

    std::string last_error;
    for (std::size_t i = 0; i < candidates.size(); ++i)
    {
        // A rejected key spends the seed it was computed from: every attempt
        // asks for a new one. Some firmware drops the session on a bad key, so
        // re-enter it once if the second seed request goes unanswered.
        auto seed_resp = uds.request(0x27, {0x01});
        if (!seed_resp && i > 0)
        {
            (void)uds.request(0x10, {0x85});
            seed_resp = uds.request(0x27, {0x01});
        }
        if (!seed_resp)
        {
            return Result<void>::error("requestSeed 27 01: " + seed_resp.error());
        }
        if (seed_resp->size() < 4)
        {
            return Result<void>::error("requestSeed: short seed response");
        }
        const std::array<uint8_t, 3> seed{(*seed_resp)[1], (*seed_resp)[2], (*seed_resp)[3]};

        const std::vector<uint8_t>& salt = candidates[i].empty() ? kStockSalt : candidates[i];
        nckey::Params p;
        p.salt = salt;
        const auto key = nckey::compute_key(p, seed);

        auto r = uds.request(0x27, {0x02, key[0], key[1], key[2]});
        if (r)
        {
            unlocked_salt_ = salt;
            return {};
        }
        last_error = "sendKey 27 02: " + r.error();
        // 0x35 invalidKey: the next candidate may be right. Anything else - 0x36
        // exceededNumberOfAttempts, 0x37 requiredTimeDelayNotExpired, a timeout -
        // means stop now, before the ECU locks us out for real.
        if (r.error().find("NRC 0x35") == std::string::npos)
        {
            break;
        }
    }
    return Result<void>::error(last_error);
}

Mx5Flash::Identity Mx5Flash::identify_ecu()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);

    // Ask by the standard identifiers first, then the Mazda-specific one the
    // cal-id lives behind. Anything the ECU refuses is simply left blank.
    const auto text = [&](uint16_t did) -> std::string
    {
        auto r = uds.read_data_by_id(did);
        if (!r)
        {
            return {};
        }
        const std::vector<uint8_t>& d = *r;
        const std::size_t off = d.size() >= 2 ? 2 : 0;
        std::string out;
        for (std::size_t i = off; i < d.size(); ++i)
        {
            if (d[i] >= 0x20 && d[i] < 0x7F)
            {
                out.push_back(static_cast<char>(d[i]));
            }
        }
        while (!out.empty() && out.back() == ' ')
        {
            out.pop_back();
        }
        return out;
    };

    Identity id;
    id.vin = text(0xF190);         // ISO 14229 VIN
    id.part_number = text(0xF187); // system supplier ECU software number
    id.serial = text(0xF18C);      // ECU serial number
    id.cal_id = ecu_cal_id();
    return id;
}

Result<std::vector<uint8_t>> Mx5Flash::read_block(uint32_t address, uint16_t length)
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);

    const std::vector<uint8_t> params = {
        static_cast<uint8_t>(address >> 24), static_cast<uint8_t>(address >> 16), static_cast<uint8_t>(address >> 8),
        static_cast<uint8_t>(address),       static_cast<uint8_t>(length >> 8),   static_cast<uint8_t>(length),
    };
    auto r = uds.request(0x23, params);
    if (!r)
    {
        return Result<std::vector<uint8_t>>::error(r.error());
    }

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

    uint16_t blk = kBlockSize;
    if (auto probe = read_block(0, kFastBlockSize); probe && probe->size() == kFastBlockSize)
    {
        blk = kFastBlockSize;
    }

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
