#pragma once

/// @file capturing_channel.h
/// An IChannel that records every frame that crosses it.
///
/// A flash write that fails on a real ECU is nearly impossible to debug without
/// the bus trace: the whole placement model (see docs/mx5-flash-protocol.md §5)
/// is inferred, not observed, and the first bench write is the only chance to
/// confirm it. So this decorator sits between the writer and the real channel,
/// passes everything through untouched, and keeps a timestamped, **directioned**
/// record — Tx (what we sent) vs Rx (what the ECU answered), which is exactly
/// the distinction a placement bug turns on.
///
/// It decorates rather than modifies: `Mx5Writer`, the logger and the read path
/// all capture by being handed one of these instead of the raw channel, with no
/// change to any of them.
///
/// Output is Vector `.asc` — the format every CAN tool and the community read,
/// and one that carries direction natively.

#include <chrono>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "mx5/mx5_sdk.h" // cansdk bridge (Result, IChannel…); self-contained, no CANmatik glue

namespace canmatik::mx5studio
{

class CapturingChannel : public IChannel
{
public:
    /// `inner` is not owned and must outlive the capture.
    explicit CapturingChannel(IChannel& inner);

    // --- IChannel: everything delegates, write/read also record -------------
    void open(uint32_t bitrate, BusProtocol protocol = BusProtocol::CAN) override;
    void close() override;
    [[nodiscard]] std::vector<CanFrame> read(uint32_t timeout_ms) override;
    void write(const CanFrame& frame) override;
    void setFilter(uint32_t mask, uint32_t pattern) override;
    void clearFilters() override;
    [[nodiscard]] bool isOpen() const override;

    // Native ISO-TP is delegated straight through. When the adapter segments in
    // hardware the individual CAN frames never reach us, so there is nothing per
    // frame to record; we log one Tx/Rx marker per PDU instead (dlc-clamped).
    [[nodiscard]] bool supportsHwIsoTp() const override
    {
        return inner_.supportsHwIsoTp();
    }
    [[nodiscard]] Result<void> sendHwIsoTp(uint32_t tx_id, uint32_t rx_id,
                                           const std::vector<uint8_t>& pdu) override;
    [[nodiscard]] Result<std::vector<uint8_t>> recvHwIsoTp(uint32_t timeout_ms) override;

    // --- the capture --------------------------------------------------------
    struct Record
    {
        double t_s = 0;  ///< seconds since the first recorded frame
        bool tx = false; ///< true = we sent it, false = the ECU answered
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

    /// Write the capture as a Vector `.asc` trace.
    [[nodiscard]] Result<void> save_asc(const std::string& path) const;

    /// Start a write-through `.asc` trace. Every subsequently captured record
    /// is appended and flushed before the transport continues, so a Ctrl-C or
    /// a wedged adapter cannot discard the only evidence from a destructive
    /// operation. Existing in-memory records are written first.
    [[nodiscard]] Result<void> start_live_asc(const std::string& path);

    /// Flush and close a write-through trace. `live_path()` remains available
    /// after closing so callers can put it in their operation report.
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
    uint32_t hw_rx_id_ = 0; ///< response id paired by the latest native ISO-TP send
};

} // namespace canmatik::mx5studio
