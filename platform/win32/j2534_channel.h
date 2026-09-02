/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include "transport/channel.h"
#include "platform/win32/j2534_defs.h"

#include <cstdint>
#include <atomic>

namespace canmatik
{

class J2534DllLoader;

class J2534Channel : public IChannel
{
public:
    J2534Channel(J2534DllLoader& dll, unsigned long device_id);
    ~J2534Channel() override;

    void open(uint32_t bitrate, BusProtocol protocol = BusProtocol::CAN) override;

    void close() override;

    [[nodiscard]] std::vector<CanFrame> read(uint32_t timeout_ms) override;

    void write(const CanFrame& frame) override;

    void setFilter(uint32_t mask, uint32_t pattern) override;

    void clearFilters() override;

    void flushTxBuffer() override;

    [[nodiscard]] bool isOpen() const override;

    [[nodiscard]] bool supportsHwIsoTp() const override
    {
        return protocol_ == BusProtocol::ISO15765;
    }
    [[nodiscard]] Result<void> sendHwIsoTp(uint32_t tx_id, uint32_t rx_id, const std::vector<uint8_t>& pdu) override;
    [[nodiscard]] Result<std::vector<uint8_t>> recvHwIsoTp(uint32_t timeout_ms) override;

private:
    void ensure_flow_control_filter(uint32_t tx_id, uint32_t rx_id);

    [[nodiscard]] CanFrame convert_msg(const j2534::PASSTHRU_MSG& msg) const;

    [[nodiscard]] std::string get_last_error() const;

    J2534DllLoader& dll_;
    unsigned long device_id_ = 0;
    unsigned long channel_id_ = 0;
    uint32_t bitrate_ = 0;
    BusProtocol protocol_ = BusProtocol::CAN;
    std::atomic<bool> open_{false};

    [[nodiscard]] bool is_j1850() const
    {
        return protocol_ == BusProtocol::J1850_VPW || protocol_ == BusProtocol::J1850_PWM;
    }

    uint64_t last_raw_ts_ = 0;
    uint64_t rollover_offset_ = 0;

    static constexpr unsigned long kInvalidFilterId = 0xFFFFFFFF;
    unsigned long pass_filter_id_ = kInvalidFilterId;

    unsigned long fc_filter_id_ = kInvalidFilterId;
    uint32_t fc_tx_id_ = 0, fc_rx_id_ = 0;
};

} // namespace canmatik
