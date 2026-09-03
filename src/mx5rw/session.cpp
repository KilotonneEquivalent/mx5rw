/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 * See LICENSE.
 */

#include "mx5rw/session.h"

#include "mx5/mx5_security.h"
#include "mx5/mx5_verify.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <thread>

#include "core/paths.h"
#include "mx5rw/capturing_channel.h"

#include <exception>

#include "mx5/mx5_flash.h"
#include "mx5/mx5_readfast.h"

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

// The flash-counter/_WDS unit the loader deliberately leaves erased for the ECU
// to re-stamp (firmware/nc_sbl/flash.h, FLASH_WDS_START/END).
constexpr std::size_t kWdsStart = 0xFFB00;
constexpr std::size_t kWdsEnd = 0xFFB80;

struct TraceSave
{
    std::string path;
    std::string error;
};

struct TraceTargets
{
    std::string primary;
    std::string fallback;
};

TraceTargets trace_targets(const std::string& prefix, const std::string& trace_dir)
{
    char stamp[32] = {};
    const auto wall_now = std::chrono::system_clock::now();
    const std::time_t now = std::chrono::system_clock::to_time_t(wall_now);
    const auto millis =
        std::chrono::duration_cast<std::chrono::milliseconds>(wall_now.time_since_epoch()).count() % 1000;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
    char subsecond[8] = {};
    std::snprintf(subsecond, sizeof(subsecond), "-%03lld", static_cast<long long>(millis));
    const std::string filename = prefix + "-" + stamp + subsecond + ".asc";

    namespace fs = std::filesystem;
    const auto to_utf8 = [](const fs::path& p)
    {
        const std::u8string s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };

    std::error_code ec;
    fs::path dir = trace_dir.empty() ? fs::current_path(ec) : canmatik::path_from_utf8(trace_dir);
    fs::create_directories(dir, ec);
    const fs::path primary = fs::absolute(dir / canmatik::path_from_utf8(filename), ec);
    const fs::path fallback = fs::absolute(fs::temp_directory_path(ec) / canmatik::path_from_utf8(filename), ec);
    return {to_utf8(primary), to_utf8(fallback)};
}

TraceSave save_trace_asc(CapturingChannel& capture, const std::string& prefix, const std::string& trace_dir)
{
    const TraceTargets targets = trace_targets(prefix, trace_dir);
    std::string target = targets.primary;
    auto r = capture.save_asc(target);
    if (!r)
    {
        if (auto r2 = capture.save_asc(targets.fallback); r2)
        {
            target = targets.fallback;
            r = r2;
        }
    }
    if (!r)
    {
        return TraceSave{"", r.error()};
    }
    return TraceSave{target, ""};
}

TraceSave start_live_trace_asc(CapturingChannel& capture, const std::string& prefix, const std::string& trace_dir)
{
    const TraceTargets targets = trace_targets(prefix, trace_dir);
    if (auto r = capture.start_live_asc(targets.primary); r)
    {
        return TraceSave{targets.primary, ""};
    }
    if (targets.fallback != targets.primary)
    {
        if (auto r = capture.start_live_asc(targets.fallback); r)
        {
            return TraceSave{targets.fallback, ""};
        }
        else
        {
            return TraceSave{"", r.error()};
        }
    }
    return TraceSave{"", "cannot open a live CAN trace at " + targets.primary};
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

    CapturingChannel capture(*channel_);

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

    // Prefer the loader: the stock 23 handler spends ~168 ms of every 208 ms
    // block thinking, which is most of the three and a half minutes a full read
    // used to take. In read mode the loader raises no FWE and erases nothing,
    // so the only cost of trying is the upload - and if that fails the ECU is
    // untouched and the stock read still works.
    const std::vector<uint8_t> loader = mx5::embedded_sbl();
    if (!loader.empty())
    {
        mx5::Mx5FastReader fast(capture, loader, model_->isotp);
        fast.set_key_salts(key_salts_);
        auto quick = fast.read_rom(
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
        if (quick)
        {
            const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            char rate[80];
            std::snprintf(rate, sizeof(rate), " in %.1f s (%.1f KiB/s, via the loader)", secs,
                          secs > 0 ? (static_cast<double>(quick->size()) / 1024.0) / secs : 0.0);
            log(Severity::Info, "read complete: " + std::to_string(quick->size()) + " bytes" + rate);

            if (auto saved = save_trace_asc(capture, "read", trace_dir_); !saved.path.empty())
            {
                log(Severity::Info, "CAN trace of the read saved to " + saved.path);
            }
            return quick;
        }
        log(Severity::Warning, "loader read unavailable (" + quick.error() + "); falling back to the stock read");
    }

    mx5::Mx5Flash flash(capture, model_->isotp);
    flash.set_salts(key_salts_);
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
    if (!flash.unlocked_salt().empty())
    {
        unlocked_salt_ = flash.unlocked_salt();
    }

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

    // Service 23 answers with data and no address echo, so a response that arrives
    // one message late is indistinguishable from the block that was asked for.
    // Check the dump against the ROM's own checksum table and re-read what it
    // condemns (firmware/nc_sbl/SBL.md section 13).
    const auto repair = mx5::verify_and_repair_dump(
        *rom, 0x400,
        [&](uint32_t address, uint16_t length, std::vector<uint8_t>& out) -> bool
        {
            auto block = flash.read_block(address, length);
            if (!block)
            {
                return false;
            }
            out = *block;
            return true;
        },
        [this](const std::string& m) { log(Severity::Info, m); });
    if (!repair.ok)
    {
        log(Severity::Warning, "the dump did not fully verify - compare it against a known image before trusting it");
    }
    return rom;
}

Result<Mx5Session::Verification> Mx5Session::verify_written(const std::vector<uint8_t>& image, ProgressFn progress)
{
    using R = Result<Verification>;
    if (!connected())
    {
        return R::error("not connected");
    }

    // The loader resets the PCM into the firmware it just wrote, so the first
    // request after a write always times out. Wait for it to answer again.
    log(Severity::Info, "waiting for the PCM to reboot into the new firmware");
    bool alive = false;
    for (int attempt = 0; attempt < 15; ++attempt)
    {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        if (auto v = battery_voltage(); v)
        {
            alive = true;
            char msg[64];
            std::snprintf(msg, sizeof(msg), "the ECU is answering again (battery %.2f V)", *v);
            log(Severity::Info, msg);
            break;
        }
    }
    if (!alive)
    {
        return R::error("the ECU did not come back within 30 s; cycle the ignition and read it back by hand");
    }

    // The ECU now runs the image that was just written, so its password is
    // whatever that image's security block says - not necessarily what opened
    // the session before the write. Try the image's salt first, then the rest.
    if (const auto block = mx5::find_security_block(image))
    {
        std::vector<std::vector<uint8_t>> candidates;
        candidates.emplace_back(block->salt.begin(), block->salt.end());
        for (const auto& salt : key_salts_)
        {
            if (salt != candidates.front())
            {
                candidates.push_back(salt);
            }
        }
        key_salts_ = std::move(candidates);
    }

    auto rom = read_rom(std::move(progress));
    if (!rom)
    {
        return R::error(rom.error());
    }

    Verification v;
    v.readback = *rom;
    const std::size_t n = image.size() < rom->size() ? image.size() : rom->size();
    for (std::size_t i = 0; i < n; ++i)
    {
        // The loader never programs the flash-counter/_WDS unit; the ECU
        // re-stamps it, so it is not evidence of a bad write.
        if (i >= kWdsStart && i < kWdsEnd)
        {
            continue;
        }
        if (image[i] != (*rom)[i])
        {
            if (v.differing == 0)
            {
                v.first_difference = i;
            }
            ++v.differing;
        }
    }
    v.matches = (v.differing == 0) && (image.size() == rom->size());
    if (v.matches)
    {
        log(Severity::Info, "VERIFIED: the ECU holds exactly the image that was written");
    }
    else
    {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "VERIFY MISMATCH: %zu byte(s) differ, first at 0x%05X", v.differing,
                      static_cast<unsigned>(v.first_difference));
        log(Severity::Error, msg);
    }
    return v;
}

mx5::Mx5Flash::Identity Mx5Session::identify_ecu()
{
    if (!connected())
    {
        return {};
    }
    mx5::Mx5Flash flash(*channel_, model_->isotp);
    flash.set_salts(key_salts_);
    const auto id = flash.identify_ecu();
    const auto say = [this](const char* what, const std::string& value)
    {
        if (!value.empty())
        {
            log(Severity::Info, std::string(what) + ": " + value);
        }
    };
    say("ECU VIN", id.vin);
    say("ECU cal-id", id.cal_id);
    say("ECU part number", id.part_number);
    say("ECU serial", id.serial);
    return id;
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
    writer.set_key_salts(key_salts_);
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

    CapturingChannel capture(*channel_);
    const TraceSave live_trace = start_live_trace_asc(capture, "flash", trace_dir_);
    if (live_trace.path.empty())
    {
        report.error =
            "refusing a destructive write because a durable CAN trace could not be opened: " + live_trace.error;
        log(Severity::Error, report.error);
        return report;
    }
    report.capture_path = live_trace.path;
    log(Severity::Info, "live CAN trace: " + live_trace.path);

    mx5::Mx5Writer writer(capture, model_->isotp);

    writer.set_key_salts(key_salts_);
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

    report.capture_path = live_trace.path;
    if (auto finished = capture.finish_live_asc(); finished)
    {
        log(Severity::Info,
            "CAN trace of this write saved to " + live_trace.path + " (" + std::to_string(capture.size()) + " frames)");
    }
    else
    {
        log(Severity::Warning, "live CAN trace reported a write error: " + finished.error());
    }

    if (report.ok)
    {
        log(Severity::Info, "write complete and verified: " + std::to_string(report.verified_bytes) + " bytes");
    }
    else if (report.ecu_may_be_partial)
    {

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
    writer.set_key_salts(key_salts_);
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
    const TraceSave live_trace = start_live_trace_asc(capture, "flash-erase", trace_dir_);
    if (live_trace.path.empty())
    {
        report.error =
            "refusing a destructive erase because a durable CAN trace could not be opened: " + live_trace.error;
        log(Severity::Error, report.error);
        return report;
    }
    report.capture_path = live_trace.path;
    log(Severity::Info, "live CAN trace: " + live_trace.path);

    mx5::Mx5Writer writer(capture, model_->isotp);

    writer.set_key_salts(key_salts_);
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
    report.capture_path = live_trace.path;
    if (auto finished = capture.finish_live_asc(); finished)
    {
        log(Severity::Info, "CAN trace of this erase saved to " + live_trace.path);
    }
    else
    {
        log(Severity::Warning, "live erase trace reported a write error: " + finished.error());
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

    const std::vector<uint8_t> sbl = sbl_override.empty() ? mx5::embedded_sbl() : sbl_override;
    if (sbl.empty())
    {
        report.error = sbl_override.empty() ? "no write-SBL was embedded at build (assets/mx5/nc_sbl.bin missing)"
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
        log(Severity::Info, "write: " + what);
    }
    else
    {
        log(Severity::Warning, "write: " + what + ", injected loader (" + std::to_string(sbl.size()) +
                                   " bytes), not the embedded one");
    }

    CapturingChannel capture(*channel_);
    const TraceSave live_trace = start_live_trace_asc(capture, "flash-sbl", trace_dir_);
    if (live_trace.path.empty())
    {
        report.error =
            "refusing a destructive write because a durable CAN trace could not be opened: " + live_trace.error;
        log(Severity::Error, report.error);
        return report;
    }
    report.capture_path = live_trace.path;
    log(Severity::Info, "live CAN trace: " + live_trace.path);

    mx5::Mx5Writer writer(capture, model_->isotp);

    writer.set_key_salts(key_salts_);
    report = writer.write_via_sbl(
        image, sbl,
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
    if (!writer.unlocked_salt().empty())
    {
        unlocked_salt_ = writer.unlocked_salt();
    }

    report.capture_path = live_trace.path;
    if (auto finished = capture.finish_live_asc(); finished)
    {
        log(Severity::Info,
            "CAN trace of this write saved to " + live_trace.path + " (" + std::to_string(capture.size()) + " frames)");
    }
    else
    {
        log(Severity::Warning, "live CAN trace reported a write error: " + finished.error());
    }

    if (report.ok && report.needs_power_cycle)
    {
        log(Severity::Info, "the firmware was updated, but not verified yet");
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

mx5::PostMortem Mx5Session::post_mortem(const std::vector<uint8_t>& image)
{
    mx5::PostMortem pm;
    if (!connected())
    {
        pm.error = "not connected";
        return pm;
    }
    const std::vector<uint8_t> sbl = mx5::embedded_sbl();
    if (sbl.empty())
    {
        pm.error = "no write-SBL was embedded at build (assets/mx5/nc_sbl.bin missing)";
        log(Severity::Error, pm.error);
        return pm;
    }
    log(Severity::Info, "post-mortem: asking the PCM what the loader recorded (no flash is touched)");

    CapturingChannel capture(*channel_);
    mx5::Mx5Writer writer(capture, model_->isotp);
    writer.set_key_salts(key_salts_);
    pm = writer.post_mortem(image, sbl);
    if (auto saved = save_trace_asc(capture, "flash-postmortem", trace_dir_); !saved.path.empty())
    {
        pm.capture_path = saved.path;
        log(Severity::Info, "CAN trace of the post-mortem saved to " + saved.path);
    }
    log(pm.ok ? Severity::Info : Severity::Warning,
        "post-mortem: " + std::string(mx5::ecu_state_name(pm.state)) + (pm.error.empty() ? "" : " — " + pm.error));
    return pm;
}

Result<void> Mx5Session::ecu_reset()
{
    if (!connected())
    {
        return Result<void>::error("not connected");
    }
    cansdk::IsoTpTransport tp(*channel_, model_->isotp);

    if (auto sent = tp.send({0x11, 0x01}); !sent)
    {
        const std::string error = "ECU reset request was not sent: " + sent.error();
        log(Severity::Error, error);
        return Result<void>::error(error);
    }

    auto reply = tp.recv(model_->isotp.total_timeout_ms);
    if (!reply)
    {
        const std::string& why = reply.error();
        if (why.find("timeout") != std::string::npos || why.find("no response") != std::string::npos)
        {
            log(Severity::Info, "ECU reset (11 01) was sent; no reply — the ECU is resetting");
            return {};
        }
        const std::string error = "ECU reset was sent, but receiving its response failed: " + why;
        log(Severity::Error, error);
        return Result<void>::error(error);
    }
    if (reply->size() >= 3 && (*reply)[0] == 0x7F)
    {
        char code[8];
        std::snprintf(code, sizeof(code), "0x%02X", (*reply)[2]);
        const std::string error =
            std::string("ECU rejected reset with NRC ") + code + " (" + cansdk::nrc_to_string((*reply)[2]) + ")";
        log(Severity::Error, error);
        return Result<void>::error(error);
    }
    if (reply->size() < 2 || (*reply)[0] != 0x51 || (*reply)[1] != 0x01)
    {
        const std::string error = "ECU returned a malformed/unexpected response to reset";
        log(Severity::Error, error);
        return Result<void>::error(error);
    }

    log(Severity::Info, "ECU reset (11 01) acknowledged");
    return {};
}

} // namespace canmatik::mx5studio
