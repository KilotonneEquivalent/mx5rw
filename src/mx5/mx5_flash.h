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

    /// Whatever the ECU will say about itself: VIN, calibration and part
    /// numbers, serial. Recorded in the log so an ECU whose password has been
    /// lost can still be identified later.
    struct Identity
    {
        std::string vin;
        std::string cal_id;
        std::string part_number;
        std::string serial;
    };
    [[nodiscard]] Identity identify_ecu();

    using Progress = std::function<bool(std::size_t, std::size_t)>;

    [[nodiscard]] Result<std::vector<uint8_t>> read_rom(Progress progress = {});

    [[nodiscard]] cansdk::IsoTpConfig& config()
    {
        return cfg_;
    }

    // SecurityAccess key candidates, tried in order until the ECU accepts one.
    // A salt is the 5-byte password the ECU keeps in its security block
    // ("MazdA" from the factory); an empty salt means that stock value. Each
    // attempt asks for a fresh seed. A lockout NRC (0x36/0x37) stops the search.
    void set_salt(std::vector<uint8_t> salt)
    {
        salts_.assign(1, std::move(salt));
    }
    void set_salts(std::vector<std::vector<uint8_t>> salts)
    {
        salts_ = std::move(salts);
    }
    // The salt the ECU last accepted; empty until unlock() has succeeded.
    [[nodiscard]] const std::vector<uint8_t>& unlocked_salt() const
    {
        return unlocked_salt_;
    }

private:
    IChannel& channel_;
    cansdk::IsoTpConfig cfg_;
    std::vector<std::vector<uint8_t>> salts_;
    std::vector<uint8_t> unlocked_salt_;
};

} // namespace canmatik::mx5
