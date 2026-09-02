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
#include "mx5/mx5_rom.h"

namespace canmatik::mx5
{

class Mx5Flash
{
public:
    explicit Mx5Flash(IChannel& channel, cansdk::IsoTpConfig cfg = {0x7E0, 0x7E8});

    [[nodiscard]] Result<void> tester_present();
    [[nodiscard]] Result<void> enter_session();
    [[nodiscard]] Result<void> unlock();
    [[nodiscard]] Result<std::vector<uint8_t>> read_block(uint32_t address, uint16_t length);

    [[nodiscard]] Result<int> engine_rpm();

    [[nodiscard]] Result<double> battery_voltage();

    [[nodiscard]] std::string ecu_cal_id();

    using Progress = std::function<bool(std::size_t, std::size_t)>;

    [[nodiscard]] Result<std::vector<uint8_t>> read_rom(Progress progress = {});

    [[nodiscard]] cansdk::IsoTpConfig& config()
    {
        return cfg_;
    }

    // SecurityAccess salt. Empty = the stock Mazda key. A non-empty salt is used
    // as the nckey Params salt, which is how MazdaEdit/Epifan-locked ECUs differ.
    void set_salt(std::vector<uint8_t> salt)
    {
        salt_ = std::move(salt);
    }

private:
    IChannel& channel_;
    cansdk::IsoTpConfig cfg_;
    std::vector<uint8_t> salt_;
};

} // namespace canmatik::mx5
