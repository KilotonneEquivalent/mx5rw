#pragma once

/// @file mx5_rom.h
/// Mazda MX-5 ROM handling: calibration-id detection, the Denso/SH checksum,
/// and checksum correction — all recovered from the romdrop decompile.
///
/// The NC PCM is a Renesas SH7058 with a 1 MB big-endian flash. A ROM carries a
/// table of checksum ranges near its end; each stored checksum is
/// `0x5AA5A55A - sum(big-endian 32-bit words)` over the range the table names
/// (whose stored `end` is the INCLUSIVE last byte). Writing an
/// edited ROM the ECU will accept requires recomputing these, which this module
/// does exactly as the original tool (romdrop `FUN_00401482`/`FUN_004014b7`).

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "mx5/mx5_sdk.h"

namespace canmatik::mx5
{

/// NC 1 MB ROM constant: where the cal-id string lives (from the ECUFlash
/// definitions' `internalidaddress`). Six ASCII characters, e.g. "LF9JED".
inline constexpr std::size_t kNcRomSize = 0x100000;
/// Where the identity block sits in the two layouts seen across the family.
/// It is *not* at a single fixed address: 76 of 100 factory images put it at
/// 0xB8000 and 18 at 0xC0000, so anything that assumes one address misreads
/// roughly a fifth of all NC calibrations. `find_identity` locates it properly.
inline constexpr std::size_t kNcIdentityBaseLow = 0xB8000;
inline constexpr std::size_t kNcIdentityBaseHigh = 0xC0000;
inline constexpr std::size_t kNcCalIdLength = 6;

/// Offsets inside the identity block.
inline constexpr std::size_t kNcIdCal = 0x00;     ///< 6 chars, e.g. "LFH9ED"
inline constexpr std::size_t kNcIdVersion = 0x06; ///< 6 chars, e.g. "0W.Z02"
inline constexpr std::size_t kNcIdPart = 0x11;    ///< 8 chars, e.g. "04N04600"
inline constexpr std::size_t kNcIdDate = 0x31;    ///< 3 BCD bytes: yy mm dd
inline constexpr std::size_t kNcIdMarker = 0x34;  ///< "Copr.DENSO"

/// Deprecated: the LFH9ED-family address of the cal-id *inside the build
/// filename string*. Kept because older notes and scripts refer to it.
inline constexpr std::size_t kNcCalIdAddress = 0xB8046;

/// Checksum-correction table: entries of {start,end,checksum} big-endian u32,
/// from `base+kChecksumTableBegin` up to `base+kChecksumTableEnd`.
inline constexpr std::size_t kNcChecksumTableBegin = 0xFF650;
inline constexpr std::size_t kNcChecksumTableEnd = 0xFF7FC;

/// The identity CRC32 (and the patch XOR) cover the ROM from here to the end;
/// the first 0x2000 bytes are excluded (romdrop `FUN_00405adb`, offset 0x2000).
inline constexpr std::size_t kNcCrcStart = 0x2000;

/// CRC32 (poly 0xEDB88320) over [start,end) — the value romdrop stores per
/// cal-id in romdrop.crc for factory / patch / patched validation.
[[nodiscard]] uint32_t crc32(const uint8_t* data, std::size_t len);

/// The ROM's identity CRC32 over [kNcCrcStart, size). Compare against the
/// factory value to decide "is this a stock ROM".
[[nodiscard]] uint32_t identity_crc(const std::vector<uint8_t>& rom);

/// Read a big-endian 32-bit word (romdrop FUN_00401476).
[[nodiscard]] uint32_t read_be32(const uint8_t* p);

/// Checksum over [start,end) in 4-byte steps (romdrop FUN_00401482):
/// `0x5AA5A55A - Σ big-endian words`.
[[nodiscard]] uint32_t checksum_range(const std::vector<uint8_t>& rom, std::size_t start, std::size_t end);

/// One entry of the in-ROM checksum table.
/// NOTE: `end` is the **inclusive** last byte of the covered range, as stored by
/// the ECU (stock entries end at ...FFF). Verified against a real ROM: treating
/// it as exclusive drops the last word and produces checksums the ECU rejects.
struct ChecksumEntry
{
    uint32_t start = 0;
    uint32_t end = 0;      ///< inclusive last byte
    uint32_t stored = 0;   ///< Value currently in the ROM.
    uint32_t computed = 0; ///< What it should be.
    [[nodiscard]] bool ok() const
    {
        return stored == computed;
    }
};

/// Parse the checksum table and compute each entry (does not modify the ROM).
[[nodiscard]] std::vector<ChecksumEntry> checksum_entries(const std::vector<uint8_t>& rom);

/// True when every checksum in the table matches — i.e. the ROM is internally
/// consistent and the ECU would accept it.
[[nodiscard]] bool checksums_valid(const std::vector<uint8_t>& rom);

/// Recompute and fix every mismatched checksum in place (romdrop "Correct ROM
/// Checksums"). Returns how many were corrected.
[[nodiscard]] std::size_t correct_checksums(std::vector<uint8_t>& rom);

/// What we can tell about a ROM image without any network of definitions.
struct RomInfo
{
    bool size_ok = false; ///< Matches the expected 1 MB.
    std::string cal_id;   ///< The 6-char calibration id, if readable.
    bool checksums_valid = false;
    std::size_t checksum_count = 0;
};

/// Identify a ROM image: size, cal-id, checksum consistency.
[[nodiscard]] RomInfo identify(const std::vector<uint8_t>& rom);

/// Read just the cal-id from a ROM (empty if the image is too small).
/// What the PCM's own identity block says about an image.
struct RomIdentityBlock
{
    bool found = false;
    std::size_t address = 0; ///< where the block starts
    std::string cal_id;      ///< 6 chars, `_` normalised to `0` (see below)
    std::string version;     ///< e.g. "0W.Z02"
    std::string part;        ///< Mazda part suffix, e.g. "04N04600"
    std::string built;       ///< ISO date decoded from the block's BCD stamp
};

/// Find the identity block: the *last* "Copr.DENSO" marker in the image, less
/// its offset within the block. The boot area carries an earlier copy of the
/// same layout with the cal-id blanked to 0xFF, so the last one is the real one.
[[nodiscard]] RomIdentityBlock find_identity(const std::vector<uint8_t>& rom);

/// The calibration id, or empty when no identity block is present.
///
/// A trailing `_` is normalised to `0`: the ROM stores `LFZZE_`, while every
/// external reference — romdrop.crc, the ECUFlash definitions, the community's
/// filenames — writes `LFZZE0`. Normalising here means lookups match without
/// every caller having to know.
[[nodiscard]] std::string read_cal_id(const std::vector<uint8_t>& rom);

/// Which NC the image is for. The PCM generations differ in the secondary
/// bootloader they expect, so anything that uploads an SBL has to know.
enum class NcGeneration
{
    Unknown,
    NC1,
    NC2,
};

/// Read the generation byte at 0x2030: 0x35 ('5') is NC1, 0x36/0x37 ('6'/'7')
/// are NC2. This follows nc-flash (`GEN_NC1`/`GEN_NC2_A`/`GEN_NC2_B` in its
/// constants.py), which is the implementation proven against real cars — worth
/// stating because '6' is easy to guess wrong, and guessing it wrong on a flash
/// gate would run an NC1 loader on an NC2.
[[nodiscard]] NcGeneration nc_generation(const std::vector<uint8_t>& rom);

/// "NC1" / "NC2" / "unknown", for messages.
[[nodiscard]] const char* nc_generation_name(NcGeneration g);

/// Apply a romdrop-style 1 MB patch overlay to a stock ROM, returning the
/// patched image. The patch is the same size as the ROM; the combine operation
/// is confirmed from the decompile (see mx5_rom.cpp).
[[nodiscard]] Result<std::vector<uint8_t>> apply_patch(const std::vector<uint8_t>& stock,
                                                       const std::vector<uint8_t>& patch);

/// One romdrop.crc record: the reference CRC32s for a calibration.
struct CrcRecord
{
    std::string cal_id;
    uint32_t factory = 0; ///< CRC32 of the untouched factory ROM body.
    uint32_t patch = 0;   ///< CRC32 of the .patch file body.
    uint32_t patched = 0; ///< CRC32 of a correctly patched ROM body.
};

/// The reference-checksum table (`romdrop.crc`): a 4-byte module id followed by
/// 18-byte records. Parsed from memory so it can be embedded as a resource.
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

/// What a ROM image is, judged against the reference catalog.
enum class RomKind
{
    UnknownCalId, ///< Cal-id not in the catalog (no definition/patch available).
    Stock,        ///< Body CRC matches the factory reference — safe to patch.
    Patched,      ///< Body CRC matches the correctly-patched reference.
    Custom,       ///< Cal-id known, but the body matches neither reference.
};

[[nodiscard]] const char* rom_kind_name(RomKind k);

/// Classify a ROM: read its cal-id, look it up, and compare its identity CRC to
/// the factory / patched references. This is the "is this a stock ROM" decision.
struct RomClassification
{
    RomKind kind = RomKind::UnknownCalId;
    std::string cal_id;
    uint32_t identity_crc = 0;
    const CrcRecord* record = nullptr; ///< Non-null when the cal-id is known.
};

[[nodiscard]] RomClassification classify(const std::vector<uint8_t>& rom, const CrcCatalog& catalog);

} // namespace canmatik::mx5
