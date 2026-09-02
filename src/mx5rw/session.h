/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "mx5/mx5_model.h"
#include "mx5/mx5_write.h"
#include "mx5rw/progress.h"
#include "mx5/mx5_sdk.h"

namespace canmatik::mx5studio
{

class Mx5Session
{
public:
    explicit Mx5Session(const mx5::Mx5Model& model = mx5::nc_model());

    void set_log(LogFn log)
    {
        log_ = std::move(log);
    }

    void set_provider(IDeviceProvider* provider)
    {
        provider_ = provider;
    }

    void set_trace_dir(std::string dir)
    {
        trace_dir_ = std::move(dir);
    }

    // SecurityAccess salt for a locked ECU. Empty = the stock Mazda key.
    void set_key_salt(std::vector<uint8_t> salt)
    {
        key_salt_ = std::move(salt);
    }

    [[nodiscard]] Result<std::vector<DeviceInfo>> devices();

    [[nodiscard]] Result<void> connect(const DeviceInfo& device);
    void disconnect();

    [[nodiscard]] bool connected() const
    {
        return channel_ != nullptr;
    }
    [[nodiscard]] const std::string& adapter_label() const
    {
        return adapter_label_;
    }

    [[nodiscard]] Result<std::vector<uint8_t>> read_rom(ProgressFn progress = {});

    [[nodiscard]] Result<uint32_t> flash_counter();

    [[nodiscard]] Result<int> engine_rpm();

    [[nodiscard]] Result<double> battery_voltage();

    [[nodiscard]] std::string ecu_cal_id();

    [[nodiscard]] mx5::WriteReport write_rom(const std::vector<uint8_t>& image, const mx5::FlashPlan& plan,
                                             ProgressFn progress = {});

    [[nodiscard]] mx5::WriteReport write_rom_via_sbl(const std::vector<uint8_t>& image, ProgressFn progress = {},
                                                     const std::vector<uint8_t>& sbl_override = {},
                                                     uint32_t start = mx5::kMinFlashStart);

    [[nodiscard]] mx5::WriteReport probe_program(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                                 uint32_t address, const std::vector<uint8_t>& data,
                                                 ProgressFn progress = {});

    [[nodiscard]] mx5::WriteReport erase_block(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                               uint32_t block, ProgressFn progress = {});

    [[nodiscard]] mx5::PostMortem post_mortem(const std::vector<uint8_t>& image);

    [[nodiscard]] Result<void> ecu_reset();

    [[nodiscard]] IChannel* channel()
    {
        return channel_.get();
    }

    [[nodiscard]] const mx5::Mx5Model& model() const
    {
        return *model_;
    }

private:
    void log(Severity s, const std::string& msg) const;

    const mx5::Mx5Model* model_;
    IDeviceProvider* provider_ = nullptr;
    std::unique_ptr<IChannel> channel_;
    std::string adapter_label_;
    std::string trace_dir_;
    std::vector<uint8_t> key_salt_;
    LogFn log_;
};

} // namespace canmatik::mx5studio
