/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace canmatik::mx5
{

struct EraseBlock
{
    uint32_t start = 0;
    uint32_t size = 0;

    [[nodiscard]] uint32_t end() const
    {
        return start + size;
    }
    [[nodiscard]] bool contains(uint32_t address) const
    {
        return address >= start && address < end();
    }
};

[[nodiscard]] const std::vector<EraseBlock>& sh7058_blocks();

[[nodiscard]] const EraseBlock* block_at(uint32_t address);

[[nodiscard]] uint32_t snap_to_block(uint32_t address);

inline constexpr uint32_t kMinFlashStart = 0x2000;

inline constexpr uint32_t kBootBlockSize = 0x1800;

enum class PlanOutcome
{
    Ok,
    Identical,
    BelowMinimum,
    SizeMismatch,
};

[[nodiscard]] const char* outcome_name(PlanOutcome o);

struct FlashPlan
{
    PlanOutcome outcome = PlanOutcome::SizeMismatch;
    std::string reason;

    uint32_t start = 0;
    uint32_t end = 0;

    uint32_t first_difference = 0;
    std::size_t changed_bytes = 0;

    std::vector<EraseBlock> blocks;

    [[nodiscard]] bool ok() const
    {
        return outcome == PlanOutcome::Ok;
    }
    [[nodiscard]] uint32_t length() const
    {
        return end > start ? end - start : 0;
    }
};

[[nodiscard]] FlashPlan plan_dynamic(const std::vector<uint8_t>& baseline, const std::vector<uint8_t>& image);

[[nodiscard]] FlashPlan plan_full(const std::vector<uint8_t>& image);

[[nodiscard]] std::size_t first_difference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                                           std::size_t from);

} // namespace canmatik::mx5
