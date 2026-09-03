/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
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
