/// @file mx5_rom.cpp
/// @see mx5_rom.h
///
/// Algorithms recovered from the romdrop decompile:
///   - checksum_range      FUN_00401482 : 0x5AA5A55A - Σ big-endian words
///   - correct_checksums   FUN_004014b7 : walk the table at 0xFF650, fix entries
///   - crc32               FUN_00405adb : standard CRC32, poly 0xEDB88320
///   - apply_patch         FUN @0x40432c: patched[i] ^= patch[i] for i in [0x2000,size)

#include "mx5/mx5_rom.h"

#include <cstdio>
#include <cstring>

namespace canmatik::mx5
{

uint32_t read_be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint32_t checksum_range(const std::vector<uint8_t>& rom, std::size_t start, std::size_t end)
{
    uint32_t sum = 0;
    for (std::size_t a = start; a + 4 <= end && a + 4 <= rom.size(); a += 4)
    {
        sum += read_be32(&rom[a]);
    }
    return 0x5AA5A55Au - sum;
}

std::vector<ChecksumEntry> checksum_entries(const std::vector<uint8_t>& rom)
{
    std::vector<ChecksumEntry> out;
    if (rom.size() < kNcChecksumTableEnd)
    {
        return out;
    }
    // Entries are {start,end,checksum} big-endian u32; the table runs to the end
    // marker, one entry every 12 bytes.
    for (std::size_t p = kNcChecksumTableBegin; p + 12 <= kNcChecksumTableEnd; p += 12)
    {
        ChecksumEntry e;
        e.start = read_be32(&rom[p]);
        e.end = read_be32(&rom[p + 4]);
        e.stored = read_be32(&rom[p + 8]);
        // A blank/terminated slot has no sane range; stop there.
        if (e.start >= e.end || e.end >= rom.size())
        {
            break;
        }
        // `end` in the ROM table is the INCLUSIVE last byte of the range (the
        // stock LFH9ED entries end at ...FFF), so the exclusive-end helper is
        // given end + 1. Treating it as exclusive drops the final word of every
        // range and yields checksums the ECU rejects.
        e.computed = checksum_range(rom, e.start, static_cast<std::size_t>(e.end) + 1);
        out.push_back(e);
    }
    return out;
}

bool checksums_valid(const std::vector<uint8_t>& rom)
{
    const auto entries = checksum_entries(rom);
    if (entries.empty())
    {
        return false;
    }
    for (const ChecksumEntry& e : entries)
    {
        if (!e.ok())
        {
            return false;
        }
    }
    return true;
}

std::size_t correct_checksums(std::vector<uint8_t>& rom)
{
    std::size_t fixed = 0;
    if (rom.size() < kNcChecksumTableEnd)
    {
        return 0;
    }
    for (std::size_t p = kNcChecksumTableBegin; p + 12 <= kNcChecksumTableEnd; p += 12)
    {
        const uint32_t start = read_be32(&rom[p]);
        const uint32_t end = read_be32(&rom[p + 4]);
        if (start >= end || end >= rom.size())
        {
            break;
        }
        // `end` is inclusive — see checksum_entries().
        const uint32_t computed = checksum_range(rom, start, static_cast<std::size_t>(end) + 1);
        if (read_be32(&rom[p + 8]) != computed)
        {
            // Write it back big-endian.
            rom[p + 8] = static_cast<uint8_t>(computed >> 24);
            rom[p + 9] = static_cast<uint8_t>(computed >> 16);
            rom[p + 10] = static_cast<uint8_t>(computed >> 8);
            rom[p + 11] = static_cast<uint8_t>(computed);
            ++fixed;
        }
    }
    return fixed;
}

uint32_t crc32(const uint8_t* data, std::size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i)
    {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k)
        {
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
        }
    }
    return ~crc;
}

uint32_t identity_crc(const std::vector<uint8_t>& rom)
{
    if (rom.size() <= kNcCrcStart)
    {
        return 0;
    }
    return crc32(&rom[kNcCrcStart], rom.size() - kNcCrcStart);
}

namespace
{

/// True when `n` bytes at `at` are all printable ASCII.
bool printable(const std::vector<uint8_t>& rom, std::size_t at, std::size_t n)
{
    if (at + n > rom.size())
    {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i)
    {
        if (rom[at + i] < 0x20 || rom[at + i] >= 0x7F)
        {
            return false;
        }
    }
    return true;
}

std::string text_at(const std::vector<uint8_t>& rom, std::size_t at, std::size_t n)
{
    if (at + n > rom.size())
    {
        return {};
    }
    std::string s(reinterpret_cast<const char*>(&rom[at]), n);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0'))
    {
        s.pop_back();
    }
    return s;
}

/// The block stamps its build date as three BCD bytes: yy mm dd.
std::string bcd_date(const std::vector<uint8_t>& rom, std::size_t at)
{
    if (at + 3 > rom.size())
    {
        return {};
    }
    const auto two = [](uint8_t b)
    {
        const int hi = (b >> 4) & 0x0F;
        const int lo = b & 0x0F;
        if (hi > 9 || lo > 9)
        {
            return -1;
        }
        return hi * 10 + lo;
    };
    const int y = two(rom[at]);
    const int m = two(rom[at + 1]);
    const int d = two(rom[at + 2]);
    if (y < 0 || m < 1 || m > 12 || d < 1 || d > 31)
    {
        return {};
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "20%02d-%02d-%02d", y, m, d);
    return buf;
}

} // namespace

RomIdentityBlock find_identity(const std::vector<uint8_t>& rom)
{
    RomIdentityBlock out;
    static const std::string kMarker = "Copr.DENSO";

    // Search backwards: the boot area carries an earlier block of the same
    // layout with the cal-id field blanked to 0xFF, and taking that one would
    // report every calibration in the family as unidentifiable.
    std::size_t found = std::string::npos;
    if (rom.size() >= kMarker.size())
    {
        for (std::size_t at = rom.size() - kMarker.size() + 1; at-- > 0;)
        {
            if (std::memcmp(&rom[at], kMarker.data(), kMarker.size()) == 0)
            {
                if (at < kNcIdMarker)
                {
                    continue;
                }
                const std::size_t base = at - kNcIdMarker;
                if (printable(rom, base + kNcIdCal, kNcCalIdLength))
                {
                    found = base;
                    break;
                }
            }
        }
    }
    if (found == std::string::npos)
    {
        return out;
    }

    out.found = true;
    out.address = found;
    out.cal_id = text_at(rom, found + kNcIdCal, kNcCalIdLength);
    // The ROM writes a blank sixth character as `_`; every external reference
    // writes `0`. Normalise so catalog and definition lookups just work.
    for (char& c : out.cal_id)
    {
        if (c == '_')
        {
            c = '0';
        }
    }
    out.version = text_at(rom, found + kNcIdVersion, 6);
    out.part = text_at(rom, found + kNcIdPart, 8);
    out.built = bcd_date(rom, found + kNcIdDate);
    return out;
}

std::string read_cal_id(const std::vector<uint8_t>& rom)
{
    return find_identity(rom).cal_id;
}

RomInfo identify(const std::vector<uint8_t>& rom)
{
    RomInfo info;
    info.size_ok = rom.size() == kNcRomSize;
    info.cal_id = read_cal_id(rom);
    const auto entries = checksum_entries(rom);
    info.checksum_count = entries.size();
    info.checksums_valid = checksums_valid(rom);
    return info;
}

NcGeneration nc_generation(const std::vector<uint8_t>& rom)
{
    constexpr std::size_t kGenOffset = 0x2030;
    if (rom.size() <= kGenOffset)
    {
        return NcGeneration::Unknown;
    }
    switch (rom[kGenOffset])
    {
    case 0x35: // '5'
        return NcGeneration::NC1;
    case 0x36: // '6'
    case 0x37: // '7'
        return NcGeneration::NC2;
    default:
        return NcGeneration::Unknown;
    }
}

const char* nc_generation_name(NcGeneration g)
{
    switch (g)
    {
    case NcGeneration::NC1:
        return "NC1";
    case NcGeneration::NC2:
        return "NC2";
    default:
        return "unknown";
    }
}

Result<std::vector<uint8_t>> apply_patch(const std::vector<uint8_t>& stock, const std::vector<uint8_t>& patch)
{
    if (stock.size() != patch.size())
    {
        return Result<std::vector<uint8_t>>::error("patch and ROM differ in size (" + std::to_string(patch.size()) +
                                                   " vs " + std::to_string(stock.size()) + ")");
    }
    if (stock.size() <= kNcCrcStart)
    {
        return Result<std::vector<uint8_t>>::error("ROM too small");
    }
    if (patch.empty() || patch[0] != 'L')
    {
        return Result<std::vector<uint8_t>>::error("patch does not begin with a cal-id");
    }

    // patched = stock XOR patch over [0x2000, size); the header region is left
    // untouched. Then re-derive the internal checksums so the ECU accepts it.
    std::vector<uint8_t> out = stock;
    for (std::size_t i = kNcCrcStart; i < out.size(); ++i)
    {
        out[i] = static_cast<uint8_t>(out[i] ^ patch[i]);
    }
    (void)correct_checksums(out);
    return out;
}

Result<CrcCatalog> CrcCatalog::parse(const std::vector<uint8_t>& b)
{
    // 4-byte big-endian module id, then 18-byte records: 6-char cal-id + three
    // big-endian CRC32s (factory, patch, patched).
    if (b.size() < 4 || (b.size() - 4) % 18 != 0)
    {
        return Result<CrcCatalog>::error("romdrop.crc: bad size " + std::to_string(b.size()));
    }
    CrcCatalog cat;
    cat.module_id_ = read_be32(&b[0]);
    for (std::size_t o = 4; o + 18 <= b.size(); o += 18)
    {
        CrcRecord r;
        r.cal_id.assign(reinterpret_cast<const char*>(&b[o]), 6);
        r.factory = read_be32(&b[o + 6]);
        r.patch = read_be32(&b[o + 10]);
        r.patched = read_be32(&b[o + 14]);
        cat.records_.push_back(std::move(r));
    }
    return cat;
}

const CrcRecord* CrcCatalog::find(const std::string& cal_id) const
{
    for (const CrcRecord& r : records_)
    {
        if (r.cal_id == cal_id)
        {
            return &r;
        }
    }
    return nullptr;
}

const char* rom_kind_name(RomKind k)
{
    switch (k)
    {
    case RomKind::UnknownCalId:
        return "unknown";
    case RomKind::Stock:
        return "stock";
    case RomKind::Patched:
        return "patched";
    case RomKind::Custom:
        return "custom";
    }
    return "unknown";
}

RomClassification classify(const std::vector<uint8_t>& rom, const CrcCatalog& catalog)
{
    RomClassification c;
    c.cal_id = read_cal_id(rom);
    c.identity_crc = identity_crc(rom);
    c.record = catalog.find(c.cal_id);
    if (c.record == nullptr)
    {
        c.kind = RomKind::UnknownCalId;
    }
    else if (c.identity_crc == c.record->factory)
    {
        c.kind = RomKind::Stock;
    }
    else if (c.identity_crc == c.record->patched)
    {
        c.kind = RomKind::Patched;
    }
    else
    {
        c.kind = RomKind::Custom;
    }
    return c;
}

} // namespace canmatik::mx5
