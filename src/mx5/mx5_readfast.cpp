/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
 */

#include "mx5/mx5_readfast.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>

#include "mx5/mx5_flash.h"
#include "mx5/mx5_rom.h"
#include "mx5/mx5_write.h"

namespace canmatik::mx5
{

Mx5FastReader::Mx5FastReader(IChannel& channel, std::vector<uint8_t> sbl, cansdk::IsoTpConfig cfg)
    : channel_(channel), sbl_(std::move(sbl)), cfg_(cfg)
{
}

Result<std::vector<uint8_t>> Mx5FastReader::read_rom(Progress progress)
{
    using RV = Result<std::vector<uint8_t>>;

    if (sbl_.empty())
    {
        return RV::error("no loader supplied - use the stock read");
    }
    if (block_size_ == 0 || block_size_ > 0x0FF0)
    {
        return RV::error("fast-read block size must be 1..0xFF0");
    }

    // Patch the loader into read mode before it goes anywhere near the ECU. In
    // this mode it never raises FWE and never erases: the worst a failure can
    // do is leave it sitting in RAM, which a power cycle clears.
    std::vector<uint8_t> blob = sbl_;
    if (!patch_sbl_start(blob, kMinFlashStart, kSblModeRead))
    {
        return RV::error("loader has no NCSB parameter block to patch");
    }

    // upload_loader opens the session, unlocks and requests the download
    // itself, so the keys go to the writer.
    Mx5Writer writer(channel_, cfg_);
    writer.set_key_salts(salts_);
    if (auto r = writer.upload_loader(blob, [&](const WriteProgress&) { return !progress || progress(0, kNcRomSize); });
        !r)
    {
        return RV::error("loader upload failed: " + r.error());
    }

    Mx5Flash flash(channel_, cfg_);

    // From here the loader is answering, not the firmware.
    std::vector<uint8_t> rom;
    rom.reserve(kNcRomSize);
    for (uint32_t addr = 0; addr < kNcRomSize; addr += block_size_)
    {
        const uint16_t n = static_cast<uint16_t>(std::min<std::size_t>(block_size_, kNcRomSize - addr));
        auto blk = flash.read_block(addr, n);
        if (!blk)
        {
            char at[16];
            std::snprintf(at, sizeof(at), "0x%05X", addr);
            return RV::error("read at " + std::string(at) + ": " + blk.error());
        }
        rom.insert(rom.end(), blk->begin(), blk->end());
        if (progress && !progress(rom.size(), kNcRomSize))
        {
            (void)writer.transfer_exit(); // hand the ECU back before giving up
            return RV::error("cancelled");
        }
    }

    // 37 tells the loader to reboot the ECU into its firmware. A read changes
    // nothing, so a failure here costs only an ignition cycle.
    if (auto r = writer.transfer_exit(); !r)
    {
        return RV::error("the read finished but the ECU did not restart: " + r.error() +
                         " - cycle the ignition");
    }
    return rom;
}

} // namespace canmatik::mx5
