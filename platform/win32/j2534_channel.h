#pragma once

/// @file j2534_channel.h
/// J2534Channel : IChannel — real hardware CAN channel (T029 — US1).
/// Every J2534 API call is wrapped with LOG_DEBUG per Constitution Principle II.

#include "transport/channel.h"
#include "platform/win32/j2534_defs.h"

#include <cstdint>
#include <atomic>

namespace canmatik {

class J2534DllLoader; // forward declaration

/// Real CAN channel backed by a loaded J2534 DLL.
/// Wraps PassThruConnect, PassThruReadMsgs, PassThruStartMsgFilter, etc.
class J2534Channel : public IChannel {
public:
    /// Construct with a reference to a loaded DLL and an open device ID.
    /// @param dll Reference to the already-loaded J2534 DLL (must outlive this channel).
    /// @param device_id The deviceID from PassThruOpen.
    J2534Channel(J2534DllLoader& dll, unsigned long device_id);
    ~J2534Channel() override;

    /// Open a channel at the specified bitrate and bus protocol (PassThruConnect).
    void open(uint32_t bitrate, BusProtocol protocol = BusProtocol::CAN) override;

    /// Close the CAN channel (PassThruDisconnect).
    void close() override;

    /// Read CAN frames (PassThruReadMsgs). Returns decoded CanFrames.
    [[nodiscard]] std::vector<CanFrame> read(uint32_t timeout_ms) override;

    /// Write a CAN frame (PassThruWriteMsgs).
    void write(const CanFrame& frame) override;

    /// Set a hardware pass filter (PassThruStartMsgFilter).
    void setFilter(uint32_t mask, uint32_t pattern) override;

    /// Clear all hardware filters (PassThruIoctl CLEAR_MSG_FILTERS).
    void clearFilters() override;

    /// Flush the adapter's internal TX FIFO (PassThruIoctl CLEAR_TX_BUFFER).
    void flushTxBuffer() override;

    /// Check whether the channel is open.
    [[nodiscard]] bool isOpen() const override;

    // Native ISO-TP, available when opened in BusProtocol::ISO15765.
    [[nodiscard]] bool supportsHwIsoTp() const override { return protocol_ == BusProtocol::ISO15765; }
    [[nodiscard]] Result<void> sendHwIsoTp(uint32_t tx_id, uint32_t rx_id, const std::vector<uint8_t>& pdu) override;
    [[nodiscard]] Result<std::vector<uint8_t>> recvHwIsoTp(uint32_t timeout_ms) override;

private:
    /// Ensure the ISO15765 flow-control filter for (tx_id, rx_id) is installed.
    void ensure_flow_control_filter(uint32_t tx_id, uint32_t rx_id);
    /// Convert a PASSTHRU_MSG to a CanFrame.
    [[nodiscard]] CanFrame convert_msg(const j2534::PASSTHRU_MSG& msg) const;

    /// Get the last J2534 error string from the DLL.
    [[nodiscard]] std::string get_last_error() const;

    J2534DllLoader& dll_;
    unsigned long device_id_ = 0;
    unsigned long channel_id_ = 0;
    uint32_t bitrate_ = 0;
    BusProtocol protocol_ = BusProtocol::CAN;
    std::atomic<bool> open_{false};

    /// Helper: true when protocol_ is J1850 VPW or PWM.
    [[nodiscard]] bool is_j1850() const { return protocol_ == BusProtocol::J1850_VPW || protocol_ == BusProtocol::J1850_PWM; }

    /// Timestamp tracking for 32→64 bit rollover extension
    uint64_t last_raw_ts_ = 0;        ///< Last raw 32-bit timestamp
    uint64_t rollover_offset_ = 0;    ///< Accumulated rollover offset

    /// Filter tracking
    static constexpr unsigned long kInvalidFilterId = 0xFFFFFFFF;
    unsigned long pass_filter_id_ = kInvalidFilterId;

    /// ISO15765 flow-control filter, installed on first sendHwIsoTp for its pair.
    unsigned long fc_filter_id_ = kInvalidFilterId;
    uint32_t fc_tx_id_ = 0, fc_rx_id_ = 0;
};

} // namespace canmatik
