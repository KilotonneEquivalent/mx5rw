/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "cansdk/security_access.h"
#include "mx5/mx5_sdk.h"

namespace canmatik::mx5
{

[[nodiscard]] std::array<uint8_t, 3> nc_seed_to_key(const std::array<uint8_t, 3>& seed);

struct SecurityBlock
{
    std::size_t offset = 0;
    std::array<uint8_t, 5> salt{};
    std::array<uint8_t, 3> lfsr{};
    bool is_stock = false;
};

[[nodiscard]] std::optional<SecurityBlock> find_security_block(const std::vector<uint8_t>& rom);

[[nodiscard]] std::optional<SecurityBlock>
set_security_block(std::vector<uint8_t>& rom, const std::array<uint8_t, 5>& salt, const std::array<uint8_t, 3>& lfsr);

[[nodiscard]] std::optional<SecurityBlock> reset_security_block(std::vector<uint8_t>& rom);

class NcSeedKey : public cansdk::SeedKeyProvider
{
public:
    [[nodiscard]] Result<std::vector<uint8_t>> compute(const std::vector<uint8_t>& seed) const override;
};

} // namespace canmatik::mx5
