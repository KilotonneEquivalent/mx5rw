/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace canmatik::mx5
{

struct DumpRepair
{
    bool ok = false;
    std::size_t ranges = 0;
    std::size_t bad_ranges = 0;
    std::vector<uint32_t> repaired;
    std::vector<uint32_t> unreadable;
};

using BlockReader = std::function<bool(uint32_t address, uint16_t length, std::vector<uint8_t>& out)>;
using VerifyLog = std::function<void(const std::string&)>;

[[nodiscard]] DumpRepair verify_and_repair_dump(std::vector<uint8_t>& rom, uint16_t block, const BlockReader& read,
                                                const VerifyLog& log);

} // namespace canmatik::mx5
