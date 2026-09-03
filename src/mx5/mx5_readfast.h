/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "cansdk/isotp.h"
#include "mx5/mx5_sdk.h"

namespace canmatik::mx5
{

/// The loader mode that serves flash back over CAN and touches nothing else.
inline constexpr uint32_t kSblModeRead = 4;

class Mx5FastReader
{
public:
    Mx5FastReader(IChannel& channel, std::vector<uint8_t> sbl, cansdk::IsoTpConfig cfg = {0x7E0, 0x7E8});

    using Progress = std::function<bool(std::size_t, std::size_t)>;

    [[nodiscard]] Result<std::vector<uint8_t>> read_rom(Progress progress = {});

    void set_block_size(uint16_t n)
    {
        block_size_ = n;
    }

    /// SecurityAccess keys, tried in order, exactly as Mx5Flash uses them.
    void set_key_salts(std::vector<std::vector<uint8_t>> salts)
    {
        salts_ = std::move(salts);
    }

private:
    IChannel& channel_;
    std::vector<uint8_t> sbl_;
    cansdk::IsoTpConfig cfg_;
    std::vector<std::vector<uint8_t>> salts_;
    // The loader will serve up to 0xFF0 in one ISO-TP message; the stock 23
    // handler refuses anything over 0x400, which is half the reason it is slow.
    uint16_t block_size_ = 0x0FF0;
};

} // namespace canmatik::mx5
