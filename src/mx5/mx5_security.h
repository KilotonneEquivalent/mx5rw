#pragma once

/// @file mx5_security.h
/// SecurityAccess (service 0x27) seed→key for the Mazda MX-5 (NC/ND, Denso PCM).
///
/// Recovered by reverse engineering the `romdrop` flash tool (a Ghidra decompile
/// of its stripped x86 binary; `romdrop` is released under a do-what-you-want
/// licence). The algorithm is a 24-bit LFSR keyed by the seed:
///
///   - state = {0xA9, 0x41, 0xC5}, little-endian (byte 0 is the LSB)
///   - 64 rounds; each round shifts both the seed buffer and the state right by
///     one bit and, when their outgoing LSBs differ, XORs the state with the
///     feedback polynomial {0x28, 0x90} and folds bit 7/4 of the third byte
///   - the 3-byte key is a nibble permutation of the final state
///
/// Seed and key are both **3 bytes**. See docs/mx5-flash-protocol.md.

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "cansdk/security_access.h"
#include "mx5/mx5_sdk.h"

namespace canmatik::mx5
{

/// Compute the 3-byte key for a 3-byte NC seed. Exposed directly (not only via
/// the provider) so it can be unit-tested and reused.
[[nodiscard]] std::array<uint8_t, 3> nc_seed_to_key(const std::array<uint8_t, 3>& seed);

/// The seed→key constants as they live in the firmware image. Recovered by RE:
/// a contiguous 16-byte data block, code-referenced by the seed→key routine,
/// present once per ROM at a generation-specific offset:
///
///   +0  5B  salt, ASCII ("MazdA" in stock)
///   +5  3B  padding (FF FF FF)
///   +8  3B  LFSR init state, stored big-endian (stock C5 41 A9 == {A9,41,C5})
///   +11 3B  a fixed constant (A3 95 82 in every factory ROM)
///   +14 2B  padding (FF FF)
///
/// The poly/tap constants are NOT here — they are instruction immediates in the
/// routine, so they are not exposed as data.
struct SecurityBlock
{
    std::size_t offset = 0;         ///< start of the 16-byte block in the image
    std::array<uint8_t, 5> salt{};  ///< the 5 salt bytes as stored
    std::array<uint8_t, 3> lfsr{};  ///< LFSR init in algorithm order {A9,41,C5} (un-reversed)
    bool is_stock = false;          ///< salt == "MazdA" and lfsr == {A9,41,C5}
};

/// Locate the security constant block in a ROM image. Anchors on the block's
/// fixed STRUCTURE (the FF FF FF padding and the A3 95 82 FF FF tail), NOT on the
/// stock salt bytes — so it also finds a block whose salt/LFSR were changed (a
/// re-locked ROM). Returns the first structural match, or nullopt if none.
[[nodiscard]] std::optional<SecurityBlock> find_security_block(const std::vector<uint8_t>& rom);

/// Rewrite the security block's salt and LFSR init in `rom` (in place), changing
/// the ECU's SecurityAccess key. The block is located with find_security_block;
/// its fixed structure (the FF FF FF padding, the A3 95 82 FF FF tail) is left
/// untouched. `salt` up to 5 bytes; a shorter salt is right-padded with 0xFF
/// (matching how the stock 5-byte "MazdA" sits before the padding). `lfsr` is in
/// algorithm order {A9,41,C5} and is stored big-endian at +8, exactly as the
/// firmware reads it. Returns the block as written, or nullopt if none was found.
///
/// The block lives in the checksummed cal region, so the caller MUST recompute
/// checksums (correct_checksums) before flashing — this only edits the bytes.
[[nodiscard]] std::optional<SecurityBlock> set_security_block(std::vector<uint8_t>& rom,
                                                              const std::array<uint8_t, 5>& salt,
                                                              const std::array<uint8_t, 3>& lfsr);

/// Reset the security block to the stock secret — salt "MazdA", LFSR {A9,41,C5} —
/// undoing a shop's re-lock. Returns the block written, or nullopt if none found.
[[nodiscard]] std::optional<SecurityBlock> reset_security_block(std::vector<uint8_t>& rom);

/// SeedKeyProvider binding for use with cansdk::UdsClient::unlock().
class NcSeedKey : public cansdk::SeedKeyProvider
{
public:
    [[nodiscard]] Result<std::vector<uint8_t>> compute(const std::vector<uint8_t>& seed) const override;
};

} // namespace canmatik::mx5
