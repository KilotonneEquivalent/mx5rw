/// @file mx5_plan.cpp
/// @see mx5_plan.h

#include "mx5/mx5_plan.h"

#include <cstdio>

#include "mx5/mx5_rom.h"

namespace canmatik::mx5
{

namespace
{

std::string hex(uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%X", v);
    return buf;
}

std::vector<EraseBlock> build_sh7058()
{
    std::vector<EraseBlock> b;
    uint32_t at = 0;
    for (int i = 0; i < 8; ++i) // the boot area, in 4 KB pieces
    {
        b.push_back({at, 0x1000});
        at += 0x1000;
    }
    b.push_back({at, 0x18000}); // 96 KB
    at += 0x18000;
    for (int i = 0; i < 7; ++i) // the calibration area, in 128 KB slabs
    {
        b.push_back({at, 0x20000});
        at += 0x20000;
    }
    return b;
}

} // namespace

const std::vector<EraseBlock>& sh7058_blocks()
{
    static const std::vector<EraseBlock> kBlocks = build_sh7058();
    return kBlocks;
}

const EraseBlock* block_at(uint32_t address)
{
    for (const EraseBlock& b : sh7058_blocks())
    {
        if (b.contains(address))
        {
            return &b;
        }
    }
    return nullptr;
}

uint32_t snap_to_block(uint32_t address)
{
    const EraseBlock* b = block_at(address);
    return b != nullptr ? b->start : address;
}

const char* outcome_name(PlanOutcome o)
{
    switch (o)
    {
    case PlanOutcome::Ok:
        return "ok";
    case PlanOutcome::Identical:
        return "identical";
    case PlanOutcome::BelowMinimum:
        return "below minimum";
    case PlanOutcome::SizeMismatch:
        return "size mismatch";
    }
    return "?";
}

std::size_t first_difference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, std::size_t from)
{
    const std::size_t n = a.size() < b.size() ? a.size() : b.size();
    for (std::size_t i = from; i < n; ++i)
    {
        if (a[i] != b[i])
        {
            return i;
        }
    }
    return n;
}

namespace
{

/// Fill in the parts of a plan that only depend on the chosen start.
FlashPlan finish(FlashPlan plan, const std::vector<uint8_t>& baseline, const std::vector<uint8_t>& image)
{
    plan.end = static_cast<uint32_t>(image.size());
    for (const EraseBlock& b : sh7058_blocks())
    {
        if (b.end() > plan.start)
        {
            plan.blocks.push_back(b);
        }
    }
    if (!baseline.empty())
    {
        for (std::size_t i = plan.start; i < image.size() && i < baseline.size(); ++i)
        {
            if (baseline[i] != image[i])
            {
                ++plan.changed_bytes;
            }
        }
    }
    plan.outcome = PlanOutcome::Ok;
    plan.reason = "write " + hex(plan.length()) + " bytes from " + hex(plan.start) + " (" +
                  std::to_string(plan.blocks.size()) + " erase block" + (plan.blocks.size() == 1 ? "" : "s") + ")";
    return plan;
}

} // namespace

FlashPlan plan_full(const std::vector<uint8_t>& image)
{
    FlashPlan plan;
    if (image.size() != kNcRomSize)
    {
        plan.outcome = PlanOutcome::SizeMismatch;
        plan.reason = "image is " + std::to_string(image.size()) + " bytes, expected " + std::to_string(kNcRomSize);
        return plan;
    }
    plan.start = kMinFlashStart;
    plan.first_difference = kMinFlashStart;
    return finish(std::move(plan), {}, image);
}

FlashPlan plan_dynamic(const std::vector<uint8_t>& baseline, const std::vector<uint8_t>& image)
{
    FlashPlan plan;
    if (image.size() != kNcRomSize || baseline.size() != kNcRomSize)
    {
        plan.outcome = PlanOutcome::SizeMismatch;
        plan.reason = "both images must be " + std::to_string(kNcRomSize) + " bytes (baseline " +
                      std::to_string(baseline.size()) + ", new " + std::to_string(image.size()) + ")";
        return plan;
    }

    // Anything below 0x2000 differing means the boot block itself changed. That
    // is not a "flash a bit lower" case: the protocol cannot write there at all,
    // and the region is what gets uploaded to RAM and executed. Refuse.
    const std::size_t low = first_difference(baseline, image, 0);
    if (low < kMinFlashStart)
    {
        plan.outcome = PlanOutcome::BelowMinimum;
        plan.first_difference = static_cast<uint32_t>(low);
        plan.reason = "the images differ at " + hex(static_cast<uint32_t>(low)) + ", below the " + hex(kMinFlashStart) +
                      " boot area, which this protocol cannot write";
        return plan;
    }

    const std::size_t diff = first_difference(baseline, image, kMinFlashStart);
    if (diff >= image.size())
    {
        plan.outcome = PlanOutcome::Identical;
        plan.first_difference = static_cast<uint32_t>(image.size());
        plan.reason = "the image is identical to the baseline — nothing to flash";
        return plan;
    }

    plan.first_difference = static_cast<uint32_t>(diff);
    plan.start = snap_to_block(plan.first_difference);
    return finish(std::move(plan), baseline, image);
}

} // namespace canmatik::mx5
