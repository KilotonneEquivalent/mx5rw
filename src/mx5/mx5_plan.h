#pragma once

/// @file mx5_plan.h
/// Decide *what* to flash before deciding *how*: the SH7058 erase-block map and
/// the differential planner that turns "here is a new image" into "erase and
/// write exactly this span".
///
/// Pure data and arithmetic — no transport, no ECU. That is deliberate: the
/// decision that risks an engine is the one worth testing exhaustively offline.
///
/// ## Why the plan is always contiguous-to-the-end
///
/// The romdrop protocol never tells the ECU where to put the bytes. It sends
/// `34` with a fixed address/length, then a stream of `36` blocks; the loader
/// running in the PCM's RAM derives the start from how much it is given —
/// `start = flash_end − stream_length`. So a plan is an *anchor point*, not a
/// range: pick a start, and everything above it is rewritten.
///
/// That is why romdrop snaps the first-changed offset down and then writes to
/// the end of flash, and why a "surgical" mode that erases only the differing
/// blocks is not expressible over this protocol. See docs/mx5-flash-protocol.md.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace canmatik::mx5
{

/// One flash erase block. The SH7058's are wildly uneven — small at the bottom
/// where the boot code lives, enormous at the top where the maps do.
struct EraseBlock
{
    uint32_t start = 0;
    uint32_t size = 0;

    [[nodiscard]] uint32_t end() const ///< One past the last byte.
    {
        return start + size;
    }
    [[nodiscard]] bool contains(uint32_t address) const
    {
        return address >= start && address < end();
    }
};

/// The SH7058 1 MB user MAT: 8 × 4 KB, 1 × 96 KB, 7 × 128 KB.
///
/// Recovered from romdrop's snap constants rather than a datasheet: it snaps
/// `0x2000..0x7FFF` with `& 0xF000`, `0x8000..0x1FFFF` to a flat `0x8000`, and
/// `0x20000..0xFFFFF` with `& 0xE0000`. Those three rules are exactly "round
/// down to the start of the containing erase block" for this map, which both
/// confirms the map and lets `snap_to_block` replace the magic numbers.
[[nodiscard]] const std::vector<EraseBlock>& sh7058_blocks();

/// The block containing `address`, or nullptr past the end of flash.
[[nodiscard]] const EraseBlock* block_at(uint32_t address);

/// Round `address` down to the start of its erase block. Reproduces romdrop's
/// three snap rules exactly (asserted by the tests).
[[nodiscard]] uint32_t snap_to_block(uint32_t address);

/// The lowest address the PCM will accept as a flash start. Below this live the
/// vector table and the boot loader; erasing them bricks the ECU on the bench,
/// and the loader we upload is a copy of that very region.
inline constexpr uint32_t kMinFlashStart = 0x2000;

/// The boot block the write sequence uploads into PCM RAM and runs from there,
/// so it can erase the flash it normally executes out of. It is simply the
/// bottom of the image being flashed — byte-identical across every NC
/// calibration, which is why it is never itself written.
inline constexpr uint32_t kBootBlockSize = 0x1800;

/// Why a plan came out the way it did — the thing to show the operator before
/// they authorise a write.
enum class PlanOutcome
{
    Ok,           ///< A write is needed and is safe to attempt.
    Identical,    ///< Nothing differs; flashing would spend wear for nothing.
    BelowMinimum, ///< A byte under 0x2000 differs: not flashable over this protocol.
    SizeMismatch, ///< Images are not both a full 1 MB.
};

[[nodiscard]] const char* outcome_name(PlanOutcome o);

/// What a write would actually do.
struct FlashPlan
{
    PlanOutcome outcome = PlanOutcome::SizeMismatch;
    std::string reason; ///< Human-readable, safe to show verbatim.

    uint32_t start = 0; ///< First byte written (an erase-block boundary).
    uint32_t end = 0;   ///< One past the last (always the end of flash).

    uint32_t first_difference = 0; ///< Where the images actually diverge.
    std::size_t changed_bytes = 0; ///< How many bytes differ inside [start,end).

    std::vector<EraseBlock> blocks; ///< Erase blocks the write destroys.

    [[nodiscard]] bool ok() const
    {
        return outcome == PlanOutcome::Ok;
    }
    [[nodiscard]] uint32_t length() const
    {
        return end > start ? end - start : 0;
    }
};

/// Plan a differential write of `image` given the `baseline` currently believed
/// to be in the ECU. Reproduces romdrop's algorithm: find the first byte that
/// differs at or above 0x2000, snap down to its erase block, write to the end.
[[nodiscard]] FlashPlan plan_dynamic(const std::vector<uint8_t>& baseline, const std::vector<uint8_t>& image);

/// Plan a full write — everything from 0x2000 up. Used when no baseline is
/// known, which is also romdrop's fallback when its archive file is missing.
[[nodiscard]] FlashPlan plan_full(const std::vector<uint8_t>& image);

/// First index at or above `from` where the two images differ, or `size` if
/// they are identical from there on.
[[nodiscard]] std::size_t first_difference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                                           std::size_t from);

} // namespace canmatik::mx5
