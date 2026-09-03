/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 * See LICENSE.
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

    /// Outcome of reading the ECU back after a write and comparing it.
    struct Verification
    {
        bool matches = false;
        std::size_t differing = 0;
        std::size_t first_difference = 0;
        std::vector<uint8_t> readback;
    };

    /// Wait for the PCM to reboot into the firmware just written, read it back
    /// and compare against `image`.
    ///
    /// write_rom_via_sbl() cannot verify in-session: the loader has no read
    /// service, and it resets the ECU into the new firmware when it finishes, so
    /// the bus goes quiet for a moment. This waits for the ECU to answer again,
    /// then reads (read_rom() checks the dump against the ROM's own checksum
    /// table and re-reads what it condemns) and compares.
    ///
    /// The flash-counter/_WDS unit is excluded: the loader deliberately leaves it
    /// erased for the ECU to re-stamp, so it never matches the image
    /// (firmware/nc_sbl/SBL.md section 9).
    [[nodiscard]] Result<Verification> verify_written(const std::vector<uint8_t>& image, ProgressFn progress = {});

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
