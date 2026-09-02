/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#include "mx5/mx5_verify.h"

#include <algorithm>
#include <cstdio>

#include "mx5/mx5_rom.h"

namespace canmatik::mx5
{

namespace
{

std::string fmt(const char* f, unsigned a, unsigned b = 0)
{
    char buf[160];
    std::snprintf(buf, sizeof(buf), f, a, b);
    return buf;
}

} // namespace

DumpRepair verify_and_repair_dump(std::vector<uint8_t>& rom, uint16_t block, const BlockReader& read,
                                  const VerifyLog& log)
{
    DumpRepair out;
    const auto note = [&log](const std::string& s)
    {
        if (log)
        {
            log(s);
        }
    };
    if (block == 0 || rom.empty())
    {
        return out;
    }

    for (int pass = 0; pass <= 2; ++pass)
    {
        const auto entries = checksum_entries(rom);
        out.ranges = entries.size();
        std::vector<ChecksumEntry> bad;
        for (const auto& e : entries)
        {
            if (!e.ok())
            {
                bad.push_back(e);
            }
        }
        out.bad_ranges = bad.size();
        if (entries.empty())
        {
            note(fmt("checksum table not found at 0x%05X - dump not verified",
                     static_cast<unsigned>(kNcChecksumTableBegin)));
            return out;
        }
        if (bad.empty())
        {
            out.ok = true;
            note(pass == 0 ? fmt("checksum table: all %u ranges OK - the dump is internally consistent",
                                 static_cast<unsigned>(entries.size()))
                           : fmt("checksum table: all %u ranges OK after re-reading",
                                 static_cast<unsigned>(entries.size())));
            return out;
        }
        if (pass == 2)
        {
            note(fmt("checksum table: %u range(s) still do not add up after two re-read passes - either the flash "
                     "really holds these bytes or the ROM was never checksum-corrected",
                     static_cast<unsigned>(bad.size())));
            return out;
        }

        std::vector<uint32_t> again;
        for (const auto& e : bad)
        {
            const uint32_t first = e.start / block * block;
            const uint32_t last = e.end / block * block;
            for (uint32_t a = first; a <= last && a + block <= rom.size(); a += block)
            {
                const bool stale_shaped =
                    a >= block && std::equal(rom.begin() + a, rom.begin() + a + block, rom.begin() + a - block);
                if (pass == 1 || stale_shaped)
                {
                    again.push_back(a);
                }
            }
        }
        if (again.empty())
        {
            continue;
        }
        note(fmt("%u checksum range(s) do not add up; re-reading %u block(s)", static_cast<unsigned>(bad.size()),
                 static_cast<unsigned>(again.size())));

        for (const uint32_t a : again)
        {
            std::vector<uint8_t> data;
            if (!read(a, block, data) || data.size() != block)
            {
                out.unreadable.push_back(a);
                note(fmt("re-read of 0x%05X failed", a));
                continue;
            }
            if (!std::equal(data.begin(), data.end(), rom.begin() + a))
            {
                out.repaired.push_back(a);
                note(fmt("0x%05X: re-read differs from the first read - the first one was stale", a));
                std::copy(data.begin(), data.end(), rom.begin() + a);
            }
        }
    }
    return out;
}

} // namespace canmatik::mx5
