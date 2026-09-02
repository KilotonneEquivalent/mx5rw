/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "mx5/mx5_sdk.h"

namespace canmatik::mx5studio
{

class CapturingChannel : public IChannel
{
public:
    explicit CapturingChannel(IChannel& inner);

    void open(uint32_t bitrate, BusProtocol protocol = BusProtocol::CAN) override;
    void close() override;
    [[nodiscard]] std::vector<CanFrame> read(uint32_t timeout_ms) override;
    void write(const CanFrame& frame) override;
    void setFilter(uint32_t mask, uint32_t pattern) override;
    void clearFilters() override;
    [[nodiscard]] bool isOpen() const override;

    [[nodiscard]] bool supportsHwIsoTp() const override
    {
        return inner_.supportsHwIsoTp();
    }
    [[nodiscard]] Result<void> sendHwIsoTp(uint32_t tx_id, uint32_t rx_id, const std::vector<uint8_t>& pdu) override;
    [[nodiscard]] Result<std::vector<uint8_t>> recvHwIsoTp(uint32_t timeout_ms) override;

    struct Record
    {
        double t_s = 0;
        bool tx = false;
        CanFrame frame;
    };

    [[nodiscard]] std::size_t size() const
    {
        return records_.size();
    }
    [[nodiscard]] const std::vector<Record>& records() const
    {
        return records_;
    }
    void clear();

    [[nodiscard]] Result<void> save_asc(const std::string& path) const;

    [[nodiscard]] Result<void> start_live_asc(const std::string& path);

    [[nodiscard]] Result<void> finish_live_asc();
    [[nodiscard]] const std::string& live_path() const
    {
        return live_path_;
    }

private:
    void record(bool tx, const CanFrame& frame);

    IChannel& inner_;
    std::vector<Record> records_;
    std::chrono::steady_clock::time_point start_;
    bool started_ = false;
    std::ofstream live_file_;
    std::string live_path_;
    std::string live_error_;
    uint32_t hw_rx_id_ = 0;
};

} // namespace canmatik::mx5studio
