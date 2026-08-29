/// @file mx5_readfast.cpp
/// @see mx5_readfast.h

#include "mx5/mx5_readfast.h"

#include <algorithm>
#include <string>
#include <utility>

#include "mx5/mx5_flash.h"
#include "mx5/mx5_rom.h" // kNcRomSize
#include "mx5/mx5_write.h"

namespace canmatik::mx5
{

namespace embedded
{
// Defined by tools/embed_binary.py from assets/mx5/nc_sbl.bin at build time.
extern const unsigned char mx5_sbl[];
extern const unsigned long mx5_sbl_size;
} // namespace embedded

std::vector<uint8_t> embedded_read_sbl()
{
    return std::vector<uint8_t>(embedded::mx5_sbl, embedded::mx5_sbl + embedded::mx5_sbl_size);
}

Mx5FastReader::Mx5FastReader(IChannel& channel, std::vector<uint8_t> sbl, cansdk::IsoTpConfig cfg)
    : channel_(channel), sbl_(std::move(sbl)), cfg_(cfg)
{
}

Result<std::vector<uint8_t>> Mx5FastReader::read_rom(Progress progress)
{
    using RV = Result<std::vector<uint8_t>>;

    if (sbl_.empty())
    {
        return RV::error("no read-SBL embedded (assets/mx5/nc_sbl.bin was missing at build) — use the slow read");
    }
    if (block_size_ == 0 || block_size_ > 0x0FFE)
    {
        return RV::error("invalid fast-read block size (must be 1..0xFFE)");
    }

    // 1. Upload the loader into on-chip RAM and hand control to it. The upload
    //    is tiny (0x1800) next to the 1 MB read, so it reports as 0/total.
    Mx5Writer writer(channel_, cfg_);
    if (auto r = writer.upload_loader(sbl_, [&](const WriteProgress&) { return !progress || progress(0, kNcRomSize); });
        !r)
    {
        return RV::error("read-SBL upload failed: " + r.error());
    }

    // 2. Stream the whole flash back through the running SBL — the same
    //    23/63 exchange as the stock read (Mx5Flash::read_block), but with
    //    bigger blocks the SBL answers as a multi-frame ISO-TP stream.
    Mx5Flash flash(channel_, cfg_);
    std::vector<uint8_t> rom;
    rom.reserve(kNcRomSize);

    for (uint32_t addr = 0; addr < kNcRomSize; addr += block_size_)
    {
        const uint16_t n = static_cast<uint16_t>(std::min<std::size_t>(block_size_, kNcRomSize - addr));

        // The very first read races the upload→run handoff, so give it a few
        // attempts; a read is idempotent, so retrying is safe.
        const int tries = (addr == 0) ? 4 : 1;
        std::string last_error;
        bool ok = false;
        for (int t = 0; t < tries; ++t)
        {
            auto blk = flash.read_block(addr, n);
            if (blk)
            {
                rom.insert(rom.end(), blk->begin(), blk->end());
                ok = true;
                break;
            }
            last_error = blk.error();
        }
        if (!ok)
        {
            return RV::error("fast read at " + std::to_string(addr) + ": " + last_error);
        }

        if (progress && !progress(rom.size(), kNcRomSize))
        {
            return RV::error("cancelled");
        }
    }
    return rom;
}

} // namespace canmatik::mx5
