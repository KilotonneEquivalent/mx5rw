/// @file session.cpp
/// @see session.h

#include "mx5rw/session.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>

#include "core/paths.h"
#include "mx5rw/capturing_channel.h"

#include <exception>

#include "mx5/mx5_flash.h"

#include "cansdk/isotp.h"
#include "cansdk/uds_client.h"

namespace canmatik::mx5studio
{

Mx5Session::Mx5Session(const mx5::Mx5Model& model) : model_(&model)
{
}

void Mx5Session::log(Severity s, const std::string& msg) const
{
    if (log_)
    {
        log_(s, msg);
    }
}

Result<std::vector<DeviceInfo>> Mx5Session::devices()
{
    if (provider_ == nullptr)
    {
        return Result<std::vector<DeviceInfo>>::error("no transport provider set");
    }
    // Provider backends throw; the library boundary is Result-based.
    try
    {
        auto list = provider_->enumerate();
        log(Severity::Info, "found " + std::to_string(list.size()) + " adapter(s)");
        return list;
    }
    catch (const std::exception& e)
    {
        return Result<std::vector<DeviceInfo>>::error(std::string("adapter scan failed: ") + e.what());
    }
}

Result<void> Mx5Session::connect(const DeviceInfo& device)
{
    if (provider_ == nullptr)
    {
        return Result<void>::error("no transport provider set");
    }
    disconnect();
    log(Severity::Info, "connecting: " + device.name);
    try
    {
        channel_ = provider_->connect(device);
        if (!channel_)
        {
            return Result<void>::error("provider returned no channel");
        }
        // Open in ISO15765 so the adapter performs ISO-TP framing and flow
        // control in hardware. Software ISO-TP over the 64→32-bit bridge paces
        // consecutive frames too slowly and the ECU rejects the flash-erase
        // loader block (NRC 0x72); native ISO-TP is what makes the write take.
        // See docs/mx5-flash-protocol.md and IChannel::supportsHwIsoTp.
        channel_->open(500000, BusProtocol::ISO15765);
    }
    catch (const std::exception& e)
    {
        channel_.reset();
        const std::string msg = std::string("connect failed: ") + e.what();
        log(Severity::Error, msg);
        return Result<void>::error(msg);
    }
    adapter_label_ = device.name;
    log(Severity::Info, "connected: " + device.name);
    return {};
}

void Mx5Session::disconnect()
{
    if (channel_)
    {
        log(Severity::Info, "disconnect");
    }
    channel_.reset();
    adapter_label_.clear();
}

namespace
{
// Outcome of a trace save: an absolute `path` on success, or an `error` message.
// (Result<std::string> can't be used — Result's error type is std::string too,
// so Result<std::string> is an ambiguous variant<string,string>.)
struct TraceSave
{
    std::string path;
    std::string error;
};

// Save a captured exchange to <trace_dir>/<prefix>-<stamp>.asc, falling back to
// the system temp dir when that folder is not writable. Shared by the write path
// and the SBL fast read — the one artifact that makes a failed exchange debuggable.
TraceSave save_trace_asc(CapturingChannel& capture, const std::string& prefix, const std::string& trace_dir)
{
    char stamp[32] = {};
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
    const std::string filename = prefix + "-" + stamp + ".asc";

    namespace fs = std::filesystem;
    const auto to_utf8 = [](const fs::path& p)
    {
        const std::u8string s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };

    std::error_code ec;
    fs::path dir = trace_dir.empty() ? fs::current_path(ec) : canmatik::path_from_utf8(trace_dir);
    fs::create_directories(dir, ec);

    std::string target = to_utf8(dir / canmatik::path_from_utf8(filename));
    auto r = capture.save_asc(target);
    if (!r)
    {
        const std::string fallback = to_utf8(fs::temp_directory_path(ec) / canmatik::path_from_utf8(filename));
        if (auto r2 = capture.save_asc(fallback); r2)
        {
            target = fallback;
            r = r2;
        }
    }
    if (!r)
    {
        return TraceSave{"", r.error()};
    }
    return TraceSave{to_utf8(fs::absolute(canmatik::path_from_utf8(target), ec)), ""};
}
} // namespace

Result<std::vector<uint8_t>> Mx5Session::read_rom(ProgressFn progress)
{
    if (!connected())
    {
        return Result<std::vector<uint8_t>>::error("not connected");
    }
    log(Severity::Info, "read: begin");
    const auto t0 = std::chrono::steady_clock::now();

    // Capture the whole exchange. A read that fails is otherwise blind — the
    // trace is what shows the response desync (a leftover answer arriving one
    // request behind) vs a genuine no-response. See docs / GitHub issue #6.
    CapturingChannel capture(*channel_);

    // Drain any stale/buffered responses left by a prior timed-out exchange so
    // they don't answer our first request one-behind (issue #6). Reads a few
    // times with a short timeout, discarding whatever is already queued; the
    // drained frames are captured, so the trace shows what was cleared.
    int drained = 0;
    for (int i = 0; i < 16; ++i)
    {
        if (capture.read(20).empty())
        {
            break;
        }
        ++drained;
    }
    if (drained > 0)
    {
        log(Severity::Info, "read: drained " + std::to_string(drained) + " stale frame(s) before starting");
    }

    mx5::Mx5Flash flash(capture, model_->isotp);
    auto rom = flash.read_rom(
        [&](std::size_t done, std::size_t total)
        {
            if (!progress)
            {
                return true;
            }
            Progress p;
            p.done = done;
            p.total = total;
            p.stage = "Reading ROM";
            return progress(p);
        });

    // Save the trace, success or failure — a failed read must be debuggable.
    if (auto saved = save_trace_asc(capture, "read", trace_dir_); !saved.path.empty())
    {
        log(Severity::Info,
            "CAN trace of the read saved to " + saved.path + " (" + std::to_string(capture.size()) + " frames)");
    }
    else
    {
        log(Severity::Warning, "could not save the read trace: " + saved.error);
    }

    if (!rom)
    {
        log(Severity::Error, "read failed: " + rom.error());
        return rom;
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double kbps = secs > 0 ? (static_cast<double>(rom->size()) / 1024.0) / secs : 0.0;
    char rate[64];
    std::snprintf(rate, sizeof(rate), " in %.1f s (%.1f KiB/s)", secs, kbps);
    log(Severity::Info, "read complete: " + std::to_string(rom->size()) + " bytes" + rate);
    return rom;
}

Result<int> Mx5Session::engine_rpm()
{
    if (!connected())
    {
        return Result<int>::error("not connected");
    }
    mx5::Mx5Flash flash(*channel_, model_->isotp);
    return flash.engine_rpm();
}

Result<double> Mx5Session::battery_voltage()
{
    if (!connected())
    {
        return Result<double>::error("not connected");
    }
    mx5::Mx5Flash flash(*channel_, model_->isotp);
    return flash.battery_voltage();
}

std::string Mx5Session::ecu_cal_id()
{
    if (!connected())
    {
        return {};
    }
    mx5::Mx5Flash flash(*channel_, model_->isotp);
    return flash.ecu_cal_id();
}

Result<uint32_t> Mx5Session::flash_counter()
{
    if (!connected())
    {
        return Result<uint32_t>::error("not connected");
    }
    mx5::Mx5Writer writer(*channel_, model_->isotp);
    auto n = writer.read_flash_counter();
    if (n)
    {
        log(Severity::Info, "flash counter: " + std::to_string(*n));
    }
    else
    {
        log(Severity::Warning, "flash counter unavailable: " + n.error());
    }
    return n;
}

mx5::WriteReport Mx5Session::write_rom(const std::vector<uint8_t>& image, const mx5::FlashPlan& plan,
                                       ProgressFn progress)
{
    mx5::WriteReport report;
    if (!connected())
    {
        report.error = "not connected";
        return report;
    }

    log(Severity::Warning, "WRITE: " + plan.reason);

    // Capture the whole exchange. A flash is a few thousand frames, and if it
    // fails the trace is the only way to tell where the bytes actually went.
    CapturingChannel capture(*channel_);
    mx5::Mx5Writer writer(capture, model_->isotp);
    report = writer.write(image, plan,
                          [&](const mx5::WriteProgress& wp)
                          {
                              if (!progress)
                              {
                                  return true;
                              }
                              Progress p;
                              p.done = wp.done;
                              p.total = wp.total;
                              p.stage = mx5::stage_name(wp.stage);
                              return progress(p);
                          });

    // Save the trace unconditionally, success or failure — the successful one
    // is what confirms the placement model; the failed one is what debugs it.
    // Lands in the app's own folder (the old code wrote a bare relative name into
    // the working directory, often read-only under a shortcut), with a temp-dir
    // fallback so the one artifact that debugs a flash is never lost.
    if (auto saved = save_trace_asc(capture, "flash", trace_dir_); !saved.path.empty())
    {
        report.capture_path = saved.path;
        log(Severity::Info,
            "CAN trace of this write saved to " + saved.path + " (" + std::to_string(capture.size()) + " frames)");
    }
    else
    {
        log(Severity::Warning, "could not save the CAN trace: " + saved.error);
    }

    if (report.ok)
    {
        log(Severity::Info, "write complete and verified: " + std::to_string(report.verified_bytes) + " bytes");
    }
    else if (report.ecu_may_be_partial)
    {
        // The loudest thing this library ever says, and deliberately so.
        log(Severity::Error, "WRITE FAILED WITH THE FLASH PARTIALLY WRITTEN: " + report.error +
                                 " — do not start the engine; reflash before doing anything else");
    }
    else
    {
        log(Severity::Error, "write failed before anything was erased: " + report.error);
    }
    return report;
}

mx5::WriteReport Mx5Session::probe_program(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                           uint32_t address, const std::vector<uint8_t>& data, ProgressFn progress)
{
    mx5::WriteReport report;
    if (!connected())
    {
        report.error = "not connected";
        return report;
    }
    char span[80];
    std::snprintf(span, sizeof(span), "0x%05X + %zu bytes", static_cast<unsigned>(address), data.size());
    log(Severity::Warning, std::string("PROBE write (no erase): ") + span +
                               " — programs already-erased flash; nothing the ECU reads changes");

    CapturingChannel capture(*channel_);
    mx5::Mx5Writer writer(capture, model_->isotp);
    report = writer.probe_program(image, sbl, address, data,
                                  [&](const mx5::WriteProgress& wp)
                                  {
                                      if (!progress)
                                      {
                                          return true;
                                      }
                                      Progress p;
                                      p.done = wp.done;
                                      p.total = wp.total;
                                      p.stage = mx5::stage_name(wp.stage);
                                      return progress(p);
                                  });
    if (auto saved = save_trace_asc(capture, "flash-probe", trace_dir_); !saved.path.empty())
    {
        report.capture_path = saved.path;
        log(Severity::Info, "CAN trace of this probe saved to " + saved.path);
    }
    return report;
}

mx5::WriteReport Mx5Session::erase_block(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                         uint32_t block, ProgressFn progress)
{
    mx5::WriteReport report;
    if (!connected())
    {
        report.error = "not connected";
        return report;
    }
    char span[64];
    std::snprintf(span, sizeof(span), "0x%05X", static_cast<unsigned>(block));
    log(Severity::Warning, std::string("ERASE-ONLY (DESTRUCTIVE): block ") + span +
                               " — wipes it to 0xFF; its checksums are invalid until re-flashed");

    CapturingChannel capture(*channel_);
    mx5::Mx5Writer writer(capture, model_->isotp);
    report = writer.erase_block(image, sbl, block,
                                [&](const mx5::WriteProgress& wp)
                                {
                                    if (!progress)
                                    {
                                        return true;
                                    }
                                    Progress p;
                                    p.done = wp.done;
                                    p.total = wp.total;
                                    p.stage = mx5::stage_name(wp.stage);
                                    return progress(p);
                                });
    if (auto saved = save_trace_asc(capture, "flash-erase", trace_dir_); !saved.path.empty())
    {
        report.capture_path = saved.path;
        log(Severity::Info, "CAN trace of this erase saved to " + saved.path);
    }
    return report;
}

mx5::WriteReport Mx5Session::write_rom_via_sbl(const std::vector<uint8_t>& image, ProgressFn progress,
                                              const std::vector<uint8_t>& sbl_override, uint32_t start)
{
    mx5::WriteReport report;
    if (!connected())
    {
        report.error = "not connected";
        return report;
    }

    // An injected loader (bench validation with the stock Denso blob) takes
    // precedence over the embedded clean-room SBL. The injected bytes are supplied
    // by the caller at runtime and are never embedded or committed.
    const std::vector<uint8_t> sbl = sbl_override.empty() ? mx5::embedded_sbl() : sbl_override;
    if (sbl.empty())
    {
        report.error = sbl_override.empty()
                           ? "no write-SBL was embedded at build (assets/mx5/nc_sbl.bin missing)"
                           : "the injected SBL is empty";
        log(Severity::Error, report.error);
        return report;
    }

    char span[64];
    std::snprintf(span, sizeof(span), "0x%05X..end", static_cast<unsigned>(start));
    const std::string what = (start == mx5::kMinFlashStart) ? std::string("full calibration region (") + span + ")"
                                                            : std::string("DIFFERENTIAL flash (") + span + ")";
    if (sbl_override.empty())
    {
        log(Severity::Warning, "WRITE via SBL: " + what + ", our clean-room loader");
    }
    else
    {
        log(Severity::Warning, "WRITE via SBL: " + what + ", INJECTED loader (" + std::to_string(sbl.size()) +
                                   " bytes) — NOT the embedded clean-room SBL");
    }

    // Capture the whole exchange — a flash is thousands of frames and the trace is
    // the only record of where the bytes went if it fails or needs bench triage.
    CapturingChannel capture(*channel_);
    mx5::Mx5Writer writer(capture, model_->isotp);
    report = writer.write_via_sbl(image, sbl,
                                  [&](const mx5::WriteProgress& wp)
                                  {
                                      if (!progress)
                                      {
                                          return true;
                                      }
                                      Progress p;
                                      p.done = wp.done;
                                      p.total = wp.total;
                                      p.stage = mx5::stage_name(wp.stage);
                                      return progress(p);
                                  },
                                  start);

    if (auto saved = save_trace_asc(capture, "flash-sbl", trace_dir_); !saved.path.empty())
    {
        report.capture_path = saved.path;
        log(Severity::Info,
            "CAN trace of this write saved to " + saved.path + " (" + std::to_string(capture.size()) + " frames)");
    }
    else
    {
        log(Severity::Warning, "could not save the CAN trace: " + saved.error);
    }

    if (report.ok && report.needs_power_cycle)
    {
        log(Severity::Warning, "write accepted (ECU answered 77) but NOT yet verified — cycle the ignition so the "
                               "new firmware boots, then read the ROM back to confirm the bytes");
    }
    else if (report.ok)
    {
        log(Severity::Info, "write complete: " + std::to_string(report.verified_bytes) + " bytes verified");
    }
    else if (report.ecu_may_be_partial)
    {
        log(Severity::Error, "WRITE FAILED WITH THE FLASH PARTIALLY WRITTEN: " + report.error +
                                 " — do not start the engine; reflash before doing anything else");
    }
    else
    {
        log(Severity::Error, "SBL write failed before anything was erased: " + report.error);
    }
    return report;
}

Result<void> Mx5Session::ecu_reset()
{
    if (!connected())
    {
        return Result<void>::error("not connected");
    }
    cansdk::IsoTpTransport tp(*channel_, model_->isotp);
    cansdk::UdsClient uds(tp);
    // 11 01 hard reset (the post-flash finalize romdrop/nc-flash send). The ECU
    // commonly resets before it can reply, so a missing/timed-out response is the
    // expected success case, not a failure.
    if (auto r = uds.request(0x11, {0x01}); !r)
    {
        log(Severity::Info, "ECU reset (11 01): no reply — the ECU is resetting");
        return {};
    }
    log(Severity::Info, "ECU reset (11 01) acknowledged");
    return {};
}

} // namespace canmatik::mx5studio
