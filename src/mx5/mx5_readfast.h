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
#include <vector>

#include "cansdk/isotp.h"
#include "mx5/mx5_sdk.h"

namespace canmatik::mx5
{

[[nodiscard]] std::vector<uint8_t> embedded_read_sbl();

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

private:
    IChannel& channel_;
    std::vector<uint8_t> sbl_;
    cansdk::IsoTpConfig cfg_;
    uint16_t block_size_ = 0x800;
};

} // namespace canmatik::mx5
