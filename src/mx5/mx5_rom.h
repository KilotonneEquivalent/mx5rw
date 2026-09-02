/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "mx5/mx5_sdk.h"

namespace canmatik::mx5
{

inline constexpr std::size_t kNcRomSize = 0x100000;

inline constexpr std::size_t kNcIdentityBaseLow = 0xB8000;
inline constexpr std::size_t kNcIdentityBaseHigh = 0xC0000;
inline constexpr std::size_t kNcCalIdLength = 6;

inline constexpr std::size_t kNcIdCal = 0x00;
inline constexpr std::size_t kNcIdVersion = 0x06;
inline constexpr std::size_t kNcIdPart = 0x11;
inline constexpr std::size_t kNcIdDate = 0x31;
inline constexpr std::size_t kNcIdMarker = 0x34;

inline constexpr std::size_t kNcCalIdAddress = 0xB8046;

inline constexpr std::size_t kNcChecksumTableBegin = 0xFF650;
inline constexpr std::size_t kNcChecksumTableEnd = 0xFF7FC;

inline constexpr std::size_t kNcCrcStart = 0x2000;

[[nodiscard]] uint32_t crc32(const uint8_t* data, std::size_t len);

[[nodiscard]] uint32_t identity_crc(const std::vector<uint8_t>& rom);

[[nodiscard]] uint32_t read_be32(const uint8_t* p);

[[nodiscard]] uint32_t checksum_range(const std::vector<uint8_t>& rom, std::size_t start, std::size_t end);

struct ChecksumEntry
{
    uint32_t start = 0;
    uint32_t end = 0;
    uint32_t stored = 0;
    uint32_t computed = 0;
    [[nodiscard]] bool ok() const
    {
        return stored == computed;
    }
};

[[nodiscard]] std::vector<ChecksumEntry> checksum_entries(const std::vector<uint8_t>& rom);

[[nodiscard]] bool checksums_valid(const std::vector<uint8_t>& rom);

[[nodiscard]] std::size_t correct_checksums(std::vector<uint8_t>& rom);

struct RomInfo
{
    bool size_ok = false;
    std::string cal_id;
    bool checksums_valid = false;
    std::size_t checksum_count = 0;
};

[[nodiscard]] RomInfo identify(const std::vector<uint8_t>& rom);

struct RomIdentityBlock
{
    bool found = false;
    std::size_t address = 0;
    std::string cal_id;
    std::string version;
    std::string part;
    std::string built;
};

[[nodiscard]] RomIdentityBlock find_identity(const std::vector<uint8_t>& rom);

[[nodiscard]] std::string read_cal_id(const std::vector<uint8_t>& rom);

enum class NcGeneration
{
    Unknown,
    NC1,
    NC2,
};

[[nodiscard]] NcGeneration nc_generation(const std::vector<uint8_t>& rom);

[[nodiscard]] const char* nc_generation_name(NcGeneration g);

[[nodiscard]] Result<std::vector<uint8_t>> apply_patch(const std::vector<uint8_t>& stock,
                                                       const std::vector<uint8_t>& patch);

struct CrcRecord
{
    std::string cal_id;
    uint32_t factory = 0;
    uint32_t patch = 0;
    uint32_t patched = 0;
};

class CrcCatalog
{
public:
    [[nodiscard]] static Result<CrcCatalog> parse(const std::vector<uint8_t>& bytes);

    [[nodiscard]] const CrcRecord* find(const std::string& cal_id) const;
    [[nodiscard]] std::size_t size() const
    {
        return records_.size();
    }
    [[nodiscard]] uint32_t module_id() const
    {
        return module_id_;
    }

private:
    uint32_t module_id_ = 0;
    std::vector<CrcRecord> records_;
};

enum class RomKind
{
    UnknownCalId,
    Stock,
    Patched,
    Custom,
};

[[nodiscard]] const char* rom_kind_name(RomKind k);

struct RomClassification
{
    RomKind kind = RomKind::UnknownCalId;
    std::string cal_id;
    uint32_t identity_crc = 0;
    const CrcRecord* record = nullptr;
};

[[nodiscard]] RomClassification classify(const std::vector<uint8_t>& rom, const CrcCatalog& catalog);

} // namespace canmatik::mx5
