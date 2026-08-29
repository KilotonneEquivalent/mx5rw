#pragma once

/// @file session.h
/// Mx5Session — the vehicle-side workflow: find an adapter, connect, read the
/// ROM. UI-free, transport-agnostic (the front-end injects an `IDeviceProvider`,
/// e.g. J2534 on Windows or a native USB-CAN provider), and headlessly testable.
///
/// Long operations are synchronous with a `ProgressFn` (return false to cancel);
/// the caller owns threading. Provider exceptions are converted to `Result`, so
/// this layer never throws at its callers.

#include <memory>
#include <string>
#include <vector>

#include "core/result.h"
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

    /// Where status messages go (optional).
    void set_log(LogFn log)
    {
        log_ = std::move(log);
    }

    /// The transport backend. Not owned; must outlive the session.
    void set_provider(IDeviceProvider* provider)
    {
        provider_ = provider;
    }

    /// Where to drop the CAN trace of a write (`flash-<stamp>.asc`). Give it a
    /// findable, writable folder — the executable's own directory is the natural
    /// choice. If unset, or if that folder cannot be written, the trace falls
    /// back to the system temp directory. Either way the saved path is logged in
    /// full, so it is never a mystery where it went.
    void set_trace_dir(std::string dir)
    {
        trace_dir_ = std::move(dir);
    }

    /// Discover adapters. Errors instead of throwing when a backend misbehaves.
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

    /// The whole ROM, via session + security + block reads. `progress` may
    /// cancel. Non-destructive — nothing on the ECU changes.
    [[nodiscard]] Result<std::vector<uint8_t>> read_rom(ProgressFn progress = {});

    /// How many times this PCM has been programmed. Cheap and non-destructive;
    /// read it before offering a write so the operator sees the wear.
    [[nodiscard]] Result<uint32_t> flash_counter();

    /// Engine speed in rpm, via OBD-II mode 01 PID 0x0C. Zero means the engine
    /// is stopped (ignition on). Read it before a write: the PCM cannot erase
    /// flash while the engine runs, so a non-zero value is a flash that will
    /// fail. Must be called in the default session, before a programming
    /// session is entered.
    [[nodiscard]] Result<int> engine_rpm();

    /// Battery / control-module voltage (OBD-II PID 0x42). Read before a
    /// programming session; a low battery during erase can brick the ECU.
    [[nodiscard]] Result<double> battery_voltage();

    /// The ECU's own calibration id (`22 E6 11`), empty if unread — to compare
    /// against the image before flashing (a wrong-calibration write can brick).
    [[nodiscard]] std::string ecu_cal_id();

    /// **Destructive.** Reprogram the PCM with `image` according to `plan`.
    ///
    /// Nothing here is implicit: the caller supplies the plan (so it can be
    /// shown and approved first) and an image whose checksums are already
    /// correct. `progress` may cancel, but cancelling after the erase begins
    /// does not undo it — check `WriteReport::ecu_may_be_partial`.
    [[nodiscard]] mx5::WriteReport write_rom(const std::vector<uint8_t>& image, const mx5::FlashPlan& plan,
                                             ProgressFn progress = {});

    /// **Destructive.** Reprogram the PCM with `image` by uploading OUR clean-room
    /// write-SBL (firmware/nc_sbl) and driving it, rather than replaying the stock
    /// loader (see `mx5::Mx5Writer::write_via_sbl`). Writes `start`..end of the
    /// calibration region — the default 0x2000 is the whole of it — so it takes no
    /// plan. `image` must already have correct checksums.
    ///
    /// It cannot read back in-session — the loader has no read service — so a
    /// success (`ok`) means "the ECU accepted the whole stream", and
    /// `WriteReport::needs_power_cycle` is set: our loader reboots the ECU itself
    /// (GitHub #16), but it comes up in the bootloader, so confirming the bytes
    /// still means an ignition cycle and a fresh read.
    ///
    /// BENCH-GATED (docs/mx5-fztat-api.md §8): validated offline only. Do not
    /// point it at an ECU you cannot recover over the bench header.
    ///
    /// `sbl_override`, when non-empty, is uploaded instead of the embedded
    /// clean-room loader — the injection point for bench-validating the write with
    /// the stock Denso blob (a runtime file, never embedded/committed). Empty uses
    /// `embedded_sbl()` as before.
    ///
    /// `start` selects a differential flash (GitHub #15): only the erase blocks
    /// from there up are erased and rewritten. It must be one of
    /// `mx5::sbl_erase_bases()` — derive it with `mx5::sbl_start_for(current,
    /// wanted)` — and only our loader can be parameterised.
    [[nodiscard]] mx5::WriteReport write_rom_via_sbl(const std::vector<uint8_t>& image, ProgressFn progress = {},
                                                     const std::vector<uint8_t>& sbl_override = {},
                                                     uint32_t start = mx5::kMinFlashStart);

    /// **Bench validation with no erase** (see `mx5::Mx5Writer::probe_program`).
    /// Programs `data` into a span of `image` that is already erased and outside
    /// every checksum range, so nothing is erased and nothing the ECU reads
    /// changes. The right first test of the write path on real hardware.
    [[nodiscard]] mx5::WriteReport probe_program(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                                 uint32_t address, const std::vector<uint8_t>& data,
                                                 ProgressFn progress = {});

    /// **DESTRUCTIVE erase-path validation** (see `mx5::Mx5Writer::erase_block`).
    /// Erases the top flash block and stops. The block's checksums are invalid
    /// until re-flashed — bench only, recovery staged. Read back to see 0xFF.
    [[nodiscard]] mx5::WriteReport erase_block(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                               uint32_t block, ProgressFn progress = {});

    /// Hard-reset the ECU (UDS `11 01`) — the normal post-flash finalize that
    /// reboots into the freshly written firmware (as romdrop/nc-flash do). The
    /// stock Denso loader honours it; our clean-room SBL now reboots itself after
    /// the 77 (GitHub #16), so this is redundant with our loader and only matters
    /// for an injected one. A missing or late reply is treated as success (the ECU
    /// reset before answering). Call only after a write reports `ok`.
    [[nodiscard]] Result<void> ecu_reset();

    /// The live channel, for callers that need the raw transport (flash, live
    /// tuning). Null when disconnected.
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
    std::string trace_dir_; ///< where flash-*.asc goes; empty = temp fallback
    LogFn log_;
};

} // namespace canmatik::mx5studio
