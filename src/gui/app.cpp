/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
 */

#include "gui/app.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <thread>

// windows.h defines min/max macros that break std::min/std::max.
#define NOMINMAX
#include <windows.h>

#include <commdlg.h>
#include <shlobj.h>

#include "imgui.h"

#include "gui/i18n.h"
#include "mx5/mx5_security.h"
#include "mx5/mx5_verify.h"
#include "mx5/mx5_write.h"

namespace canmatik::mx5::embedded
{
extern const unsigned char mx5_license[];
extern const unsigned long mx5_license_size;
} // namespace canmatik::mx5::embedded

#if defined(_WIN64) || defined(__x86_64__)
#include "platform/win32/bridged_j2534.h"
#else
#include "platform/win32/j2534_provider.h"
#endif

namespace mx5gui
{

using canmatik::mx5studio::Progress;
using canmatik::mx5studio::Severity;

namespace
{

ImVec4 grey(int v, float a = 1.0f)
{
    const float f = static_cast<float>(v) / 255.0f;
    return ImVec4(f, f, f, a);
}

std::string exe_dir()
{
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring w(buf);
    const auto slash = w.find_last_of(L'\\');
    if (slash != std::wstring::npos)
    {
        w.resize(slash);
    }
    std::string out(w.size() * 2 + 1, '\0');
    const int n =
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    out.resize(n > 0 ? n - 1 : 0);
    return out;
}

std::string file_dialog(bool save, const char* title, const char* suggested)
{
    char path[MAX_PATH]{};
    if (suggested)
    {
        std::snprintf(path, sizeof(path), "%s", suggested);
    }
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = "ROM images (*.bin)\0*.bin\0All files (*.*)\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = sizeof(path);
    ofn.lpstrTitle = title;
    ofn.lpstrDefExt = "bin";
    ofn.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST);
    const BOOL ok = save ? GetSaveFileNameA(&ofn) : GetOpenFileNameA(&ofn);
    return ok ? std::string(path) : std::string();
}

std::string stamped_name()
{
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    char buf[64];
    std::strftime(buf, sizeof(buf), "mx5-rom-%Y%m%d-%H%M%S.bin", &tm);
    return buf;
}

uint32_t block_sum(const uint8_t* p, std::size_t n)
{
    uint32_t s = 0;
    for (std::size_t i = 0; i + 4 <= n; i += 4)
    {
        s += (uint32_t(p[i]) << 24) | (uint32_t(p[i + 1]) << 16) | (uint32_t(p[i + 2]) << 8) | p[i + 3];
    }
    return s;
}

// Plain English for the status line. The core's stage names are meant for a
// terminal transcript; this is what a user watching a progress bar should read.
std::string friendly_stage(const std::string& stage)
{
    using canmatik::mx5::stage_name;
    using canmatik::mx5::WriteStage;
    struct Map
    {
        WriteStage stage;
        const char* text;
    };
    static const Map kMap[] = {
        {WriteStage::Session, "stage.session"},   {WriteStage::FlashCounter, "stage.counter"},
        {WriteStage::Prepare, "stage.prepare"},   {WriteStage::BootBlock, "stage.bootblock"},
        {WriteStage::Erase, "stage.erase"},       {WriteStage::Program, "stage.program"},
        {WriteStage::Finalise, "stage.finalise"}, {WriteStage::Verify, "stage.verify"},
        {WriteStage::Done, "stage.done"},
    };
    for (const Map& m : kMap)
    {
        if (stage == stage_name(m.stage))
        {
            return tr(m.text);
        }
    }
    return stage;
}

std::string trace_dir()
{
    const std::string dir = exe_dir() + "\\can_dumps";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir;
}

int printable_ascii_only(ImGuiInputTextCallbackData* data)
{
    return (data->EventChar < 0x20 || data->EventChar > 0x7E) ? 1 : 0;
}

bool salt_complete(const char* s)
{
    for (int i = 0; i < 5; ++i)
    {
        if (s[i] < 0x20 || s[i] > 0x7E)
        {
            return false;
        }
    }
    return true;
}

// Bands of the single write progress bar, and how long the erase takes. 19 s
// measured on the bench across repeated full writes (both runs of 2026-09-03);
// it is only used to animate the bar, never to decide anything.
constexpr double kEraseBase = 0.10;   // everything before the erase
constexpr double kProgramBase = 0.40; // erase ends, programming begins
constexpr double kEraseSeconds = 19.0;

// Turn the transport's wording into something worth putting in a dialog.
std::string describe_failure(const std::string& err)
{
    if (err.find("NRC 0x35") != std::string::npos)
    {
        return std::string(tr("msg.badkey")) + "\n\n" + err;
    }
    if (err.find("NRC 0x36") != std::string::npos || err.find("NRC 0x37") != std::string::npos)
    {
        return std::string(tr("msg.lockout")) + "\n\n" + err;
    }
    return err;
}

std::vector<uint8_t> salt_bytes(const char* text)
{
    std::vector<uint8_t> out;
    for (const char* c = text; *c; ++c)
    {
        out.push_back(static_cast<uint8_t>(*c));
    }
    return out;
}

} // namespace

// Light silver greys, with Soul Red reserved for the one button that can
// destroy an ECU.
void apply_theme()
{
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsLight();

    s.WindowRounding = 2.0f;
    s.FrameRounding = 2.0f;
    s.GrabRounding = 2.0f;
    s.ScrollbarRounding = 2.0f;
    s.TabRounding = 2.0f;
    s.FrameBorderSize = 1.0f;
    s.WindowBorderSize = 1.0f;
    s.WindowPadding = ImVec2(12, 12);
    s.FramePadding = ImVec2(8, 5);
    s.ItemSpacing = ImVec2(8, 7);
    s.ScrollbarSize = 14.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = grey(232);
    c[ImGuiCol_ChildBg] = grey(240);
    c[ImGuiCol_PopupBg] = grey(244);
    c[ImGuiCol_Border] = grey(178);
    c[ImGuiCol_FrameBg] = grey(250);
    c[ImGuiCol_FrameBgHovered] = grey(238);
    c[ImGuiCol_FrameBgActive] = grey(226);
    c[ImGuiCol_TitleBg] = grey(214);
    c[ImGuiCol_TitleBgActive] = grey(202);
    c[ImGuiCol_MenuBarBg] = grey(224);
    c[ImGuiCol_ScrollbarBg] = grey(236);
    c[ImGuiCol_ScrollbarGrab] = grey(190);
    c[ImGuiCol_ScrollbarGrabHovered] = grey(168);
    c[ImGuiCol_ScrollbarGrabActive] = grey(148);
    c[ImGuiCol_CheckMark] = ImVec4(0.68f, 0.09f, 0.11f, 1.0f);
    c[ImGuiCol_SliderGrab] = grey(150);
    c[ImGuiCol_SliderGrabActive] = grey(120);
    c[ImGuiCol_Button] = grey(214);
    c[ImGuiCol_ButtonHovered] = grey(198);
    c[ImGuiCol_ButtonActive] = grey(182);
    c[ImGuiCol_Header] = grey(214);
    c[ImGuiCol_HeaderHovered] = grey(200);
    c[ImGuiCol_HeaderActive] = grey(188);
    c[ImGuiCol_Separator] = grey(178);
    c[ImGuiCol_Text] = grey(28);
    c[ImGuiCol_TextDisabled] = grey(128);
    c[ImGuiCol_PlotHistogram] = ImVec4(0.68f, 0.09f, 0.11f, 1.0f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(0.68f, 0.09f, 0.11f, 0.30f);
}

App::App()
{
    log_.open(exe_dir() + "\\mx5rw.log");
    log_.line("mx5rw GUI started");
    log_.line("CAN traces: %s", trace_dir().c_str());

#if defined(_WIN64) || defined(__x86_64__)
    const std::string host = canmatik::find_j2534_host();
    if (host.empty())
    {
        provider_note_ = "J2534 bridge unavailable: canmatik-j2534-host32.exe not found";
    }
    else
    {
        provider_note_ = "J2534 (bridged through " + host + ")";
        provider_ = std::make_unique<canmatik::BridgedJ2534Provider>(host);
    }
#else
    provider_note_ = "J2534 (in-process, 32-bit)";
    provider_ = std::make_unique<canmatik::J2534Provider>();
#endif
    log_.line("backend: %s", provider_note_.c_str());
    load_settings();
    refresh_devices();
}

App::~App()
{
    cancel_.store(true);
    join_worker();
}

void App::join_worker()
{
    if (worker_.joinable())
    {
        worker_.join();
    }
}

void App::set_status(const std::string& s)
{
    std::lock_guard<std::mutex> lock(status_mu_);
    status_ = s;
}

void App::set_progress(double f)
{
    progress_.store(f < 0.0 ? 0.0 : (f > 1.0 ? 1.0 : f));
}

void App::refresh_devices()
{
    devices_.clear();
    if (!provider_)
    {
        return;
    }
    try
    {
        devices_ = provider_->enumerate();
    }
    catch (const std::exception& e)
    {
        log_.line("adapter enumeration failed: %s", e.what());
        return;
    }
    log_.line("%zu adapter(s) found", devices_.size());
    for (std::size_t i = 0; i < devices_.size(); ++i)
    {
        log_.line("  [%zu] %s", i, devices_[i].name.c_str());
    }
    if (device_ >= static_cast<int>(devices_.size()))
    {
        device_ = 0;
    }
}

void App::start(const char* what, std::function<void()> work)
{
    if (busy_.load())
    {
        return;
    }
    join_worker();
    busy_.store(true);
    cancel_.store(false);
    cancellable_.store(false);
    progress_.store(0.0);
    action_ = what;
    log_.line("--- %s ---", what);
    worker_ = std::thread(
        [this, work = std::move(work)]()
        {
            try
            {
                work();
            }
            catch (const std::exception& e)
            {
                log_.line("EXCEPTION: %s", e.what());
                set_status(std::string("failed: ") + e.what());
            }
            busy_.store(false);
        });
}

bool App::ready_to_talk()
{
    if (!provider_)
    {
        log_.line("no J2534 provider: %s", provider_note_.c_str());
        return false;
    }
    if (devices_.empty())
    {
        log_.line("no adapter selected - plug one in and press Refresh");
        return false;
    }
    return true;
}

void App::load_rom(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
    {
        log_.line("cannot open %s", path.c_str());
        return;
    }
    rom_.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    rom_path_ = path;
    rom_dirty_ = false;
    log_.line("loaded %s (%zu bytes)", path.c_str(), rom_.size());
    describe_rom();
    log_bad_checksums();
}

void App::save_rom(const std::string& path)
{
    std::ofstream f(path, std::ios::binary);
    if (!f)
    {
        log_.line("cannot write %s", path.c_str());
        return;
    }
    f.write(reinterpret_cast<const char*>(rom_.data()), static_cast<std::streamsize>(rom_.size()));
    f.close();
    rom_path_ = path;
    rom_dirty_ = false;
    log_.line("saved %s (%zu bytes)", path.c_str(), rom_.size());
}

void App::describe_rom()
{
    if (rom_.empty())
    {
        rom_summary_.clear();
        rom_checksums_ok_ = false;
        return;
    }
    const auto info = canmatik::mx5::identify(rom_);
    rom_checksums_ok_ = info.checksums_valid;
    char buf[256];
    std::snprintf(buf, sizeof(buf), "%zu bytes   cal-id %s   %zu checksum ranges: %s", rom_.size(),
                  info.cal_id.empty() ? "(unknown)" : info.cal_id.c_str(), info.checksum_count,
                  info.checksums_valid ? "all valid" : "MISMATCH");
    rom_summary_ = buf;

    rom_password_.clear();
    rom_password_stock_ = false;
    if (const auto sec = canmatik::mx5::find_security_block(rom_))
    {
        rom_password_.assign(sec->salt.begin(), sec->salt.end());
        rom_password_stock_ = sec->is_stock;
        log_.line("security block at 0x%05X: salt \"%s\" %s", static_cast<unsigned>(sec->offset),
                  rom_password_.c_str(), sec->is_stock ? "(stock Mazda key)" : "(custom)");
    }
}

void App::log_bad_checksums()
{
    const auto entries = canmatik::mx5::checksum_entries(rom_);
    std::size_t bad = 0;
    for (const auto& e : entries)
    {
        if (!e.ok())
        {
            ++bad;
            log_.line("  %06X-%06X stored %08X computed %08X  MISMATCH", e.start, e.end, e.stored, e.computed);
        }
    }
    log_.line("checksums: %zu range(s), %zu mismatch(es)%s", entries.size(), bad,
              bad == 0 ? " - the ECU would accept this image" : " - correct them before writing");
}
void App::do_fix_checksums()
{
    if (rom_.empty())
    {
        log_.line("no ROM loaded");
        return;
    }
    for (const auto& e : canmatik::mx5::checksum_entries(rom_))
    {
        if (!e.ok())
        {
            log_.line("  %06X-%06X stored %08X -> %08X", e.start, e.end, e.stored, e.computed);
        }
    }
    const std::size_t n = canmatik::mx5::correct_checksums(rom_);
    log_.line("fixed %zu checksum(s)", n);
    describe_rom();
    rom_dirty_ = true;
    set_status(n ? "checksums corrected (not yet saved)" : "nothing to fix");
}

void App::do_set_key()
{
    if (rom_.empty())
    {
        log_.line("no ROM loaded");
        return;
    }
    const std::string text = salt_complete(new_salt_) ? std::string(new_salt_, kSaltLen) : std::string();
    if (text.size() != kSaltLen)
    {
        log_.line("the new password must be exactly %d characters (got %zu)", kSaltLen, text.size());
        set_status("password must be 5 characters");
        return;
    }
    const auto current = canmatik::mx5::find_security_block(rom_);
    if (!current)
    {
        log_.line("no security block found in this ROM");
        return;
    }
    std::array<uint8_t, 5> salt{};
    std::copy(text.begin(), text.end(), salt.begin());
    const auto sec = canmatik::mx5::set_security_block(rom_, salt, current->lfsr);
    if (!sec)
    {
        log_.line("could not write the security block");
        return;
    }
    log_.line("password set to \"%s\" at 0x%05X", text.c_str(), static_cast<unsigned>(sec->offset));
    const std::size_t n = canmatik::mx5::correct_checksums(rom_);
    log_.line("checksums re-corrected (%zu)", n);
    describe_rom();
    rom_dirty_ = true;
    set_status("password changed (not yet saved)");
}

void App::do_reset_key()
{
    if (rom_.empty())
    {
        log_.line("no ROM loaded");
        return;
    }
    const auto sec = canmatik::mx5::reset_security_block(rom_);
    if (!sec)
    {
        log_.line("no security block found in this ROM");
        return;
    }
    log_.line("password reset to the stock Mazda key at 0x%05X", static_cast<unsigned>(sec->offset));
    const std::size_t n = canmatik::mx5::correct_checksums(rom_);
    log_.line("checksums re-corrected (%zu)", n);
    describe_rom();
    rom_dirty_ = true;
    set_status("password reset (not yet saved)");
}

void App::do_read()
{
    const std::string out = file_dialog(true, "Save the ROM read from the ECU", stamped_name().c_str());
    if (out.empty())
    {
        return;
    }
    const canmatik::DeviceInfo dev = devices_[static_cast<std::size_t>(device_)];
    const std::vector<std::vector<uint8_t>> salts = key_candidates();

    start("Read ROM from ECU",
          [this, out, dev, salts]()
          {
              canmatik::mx5studio::Mx5Session session;
              session.set_provider(provider_.get());
              session.set_trace_dir(trace_dir());
              session.set_key_salts(salts);
              session.set_log(
                  [this](Severity s, const std::string& m)
                  {
                      if (s == Severity::Info)
                      {
                          log_.raw(m);
                      }
                      else
                      {
                          log_.line("%s: %s", severity_name(s), m.c_str());
                      }
                  });

              set_status(tr("status.connecting"));
              if (auto r = session.connect(dev); !r)
              {
                  log_.line("connect failed: %s", r.error().c_str());
                  set_status(tr("status.connect.failed"));
                  show_message(tr("msg.read.failed"), r.error(), MsgKind::Problem);
                  return;
              }
              cancellable_.store(true); // a read changes nothing, so stopping it is safe
              (void)session.identify_ecu();
              set_status(tr("status.reading"));
              auto rom = session.read_rom(
                  [this](const Progress& p)
                  {
                      set_progress(p.fraction());
                      set_status(friendly_stage(p.stage));
                      return !cancel_.load();
                  });
              session.disconnect();
              cancellable_.store(false);
              if (!rom)
              {
                  log_.line("read failed: %s", rom.error().c_str());
                  set_status(tr("status.read.failed"));
                  show_message(cancel_.load() ? tr("msg.read.done") : tr("msg.read.failed"),
                               cancel_.load() ? std::string(tr("msg.cancelled")) : describe_failure(rom.error()),
                               cancel_.load() ? MsgKind::Info : MsgKind::Problem);
                  return;
              }
              std::ofstream f(out, std::ios::binary);
              if (f)
              {
                  f.write(reinterpret_cast<const char*>(rom->data()), static_cast<std::streamsize>(rom->size()));
                  f.close();
                  log_.line("saved %s (%zu bytes)", out.c_str(), rom->size());
              }
              else
              {
                  log_.line("cannot write %s", out.c_str());
              }
              {
                  std::lock_guard<std::mutex> lock(pending_mu_);
                  pending_rom_ = std::move(*rom);
                  pending_path_ = out;
              }
              pending_ready_.store(true);
              learn_salt(session.unlocked_salt());
              set_progress(1.0);
              set_status(tr("status.read.done"));
              show_message(tr("msg.read.done"), out, MsgKind::Info);
          });
}

void App::do_write()
{
    if (rom_.size() != canmatik::mx5::kNcRomSize)
    {
        log_.line("load a %zu-byte ROM first", canmatik::mx5::kNcRomSize);
        return;
    }
    const canmatik::DeviceInfo dev = devices_[static_cast<std::size_t>(device_)];
    const std::vector<std::vector<uint8_t>> salts = key_candidates();
    const bool fix = fix_before_write_;
    const bool verify = verify_after_write_;

    start("Write ROM to ECU",
          [this, dev, salts, fix, verify]()
          {
              std::vector<uint8_t> image = rom_;
              if (fix)
              {
                  for (const auto& e : canmatik::mx5::checksum_entries(image))
                  {
                      if (!e.ok())
                      {
                          log_.line("checksum %06X-%06X stored %08X -> %08X", e.start, e.end, e.stored, e.computed);
                      }
                  }
                  const std::size_t n = canmatik::mx5::correct_checksums(image);
                  log_.line("%zu checksum(s) corrected before writing", n);
              }
              else if (!canmatik::mx5::checksums_valid(image))
              {
                  log_.line("REFUSING: the image's checksums are invalid and correction is switched off");
                  set_status("bad checksums - refused");
                  return;
              }

              canmatik::mx5studio::Mx5Session session;
              session.set_provider(provider_.get());
              session.set_trace_dir(trace_dir());
              session.set_key_salts(salts);
              session.set_log(
                  [this](Severity s, const std::string& m)
                  {
                      if (s == Severity::Info)
                      {
                          log_.raw(m);
                      }
                      else
                      {
                          log_.line("%s: %s", severity_name(s), m.c_str());
                      }
                  });

              set_status(tr("status.connecting"));
              if (auto r = session.connect(dev); !r)
              {
                  log_.line("connect failed: %s", r.error().c_str());
                  set_status(tr("status.connect.failed"));
                  show_message(tr("msg.write.failed"), r.error(), MsgKind::Problem);
                  return;
              }
              (void)session.identify_ecu();

              if (auto v = session.battery_voltage(); v)
              {
                  log_.line("battery: %.2f V", *v);
              }
              if (auto rpm = session.engine_rpm(); rpm)
              {
                  log_.line("engine rpm: %d", *rpm);
              }
              if (const auto block = canmatik::mx5::find_security_block(image))
              {
                  const std::string img_pw(block->salt.begin(), block->salt.end());
                  if (!session.unlocked_salt().empty() &&
                      img_pw != std::string(session.unlocked_salt().begin(), session.unlocked_salt().end()))
                  {
                      log_.line("NOTE: the ECU password changes to \"%s\" when this write finishes", img_pw.c_str());
                  }
              }
              const std::string ecu_cal = session.ecu_cal_id();
              log_.line("ECU cal-id: %s", ecu_cal.empty() ? "(unknown)" : ecu_cal.c_str());

              const char* program_stage = canmatik::mx5::stage_name(canmatik::mx5::WriteStage::Program);
              const char* erase_stage = canmatik::mx5::stage_name(canmatik::mx5::WriteStage::Erase);
              std::size_t blocks = 0;
              std::size_t last_done = 0;

              set_status(tr("status.writing"));
              auto report = session.write_rom_via_sbl(
                  image,
                  [&](const Progress& p)
                  {
                      // One bar for the whole write: a slice for getting the
                      // loader in, a slice for the erase (which reports no bytes,
                      // so the UI thread interpolates it over the measured 19 s),
                      // and the rest for programming.
                      if (p.stage == erase_stage)
                      {
                          if (!erasing_.exchange(true))
                          {
                              erase_started_ms_.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                          std::chrono::steady_clock::now().time_since_epoch())
                                                          .count());
                          }
                          set_progress(kEraseBase);
                      }
                      else if (p.stage == program_stage)
                      {
                          erasing_.store(false);
                          set_progress(kProgramBase + (1.0 - kProgramBase) * p.fraction());
                      }
                      else
                      {
                          erasing_.store(false);
                          set_progress(kEraseBase * p.fraction());
                      }
                      set_status(friendly_stage(p.stage));
                      if (p.stage == program_stage && p.done > last_done)
                      {
                          const uint32_t addr = canmatik::mx5::kMinFlashStart + static_cast<uint32_t>(blocks) * 0x400u;
                          if (addr + 0x400u <= image.size())
                          {
                              log_.line("block %06X  sum %08X  programmed", addr, block_sum(&image[addr], 0x400));
                          }
                          ++blocks;
                          last_done = p.done;
                      }
                      return !cancel_.load();
                  });

              for (const std::string& n : report.notes)
              {
                  log_.line("note: %s", n.c_str());
              }
              if (report.resent_blocks != 0)
              {
                  log_.line("%zu block(s) reached the loader stale and were re-sent", report.resent_blocks);
              }
              if (!report.capture_path.empty())
              {
                  log_.line("CAN trace: %s", report.capture_path.c_str());
              }

              if (!report.ok)
              {
                  log_.line("WRITE FAILED at stage '%s': %s", canmatik::mx5::stage_name(report.reached),
                            report.error.c_str());
                  const std::string why =
                      canmatik::mx5::describe_sbl_exception(report.error, canmatik::mx5::embedded_sbl().size());
                  if (!why.empty())
                  {
                      log_.raw(why);
                  }
                  const std::string vfy = canmatik::mx5::describe_sbl_verify_failure(report.error);
                  if (!vfy.empty())
                  {
                      log_.raw(vfy);
                  }
                  const std::string fz = canmatik::mx5::describe_fztat_status(report.error);
                  if (!fz.empty())
                  {
                      log_.raw(fz);
                  }
                  if (report.ecu_may_be_partial)
                  {
                      log_.line("THE ECU MAY BE PARTIALLY WRITTEN. Do NOT switch the ignition off: run the "
                                "post-mortem first (mx5rw_cli write --image <rom> --postmortem).");
                  }
                  session.disconnect();
                  set_status(tr("status.write.failed"));
                  show_message(tr("msg.write.failed"), describe_failure(report.error), MsgKind::Problem);
                  return;
              }

              log_.line("write accepted: %u bytes streamed", static_cast<unsigned>(report.length));
              // The ECU now boots this image, so its password is whatever the
              // image's security block says. Remember it, or the next operation
              // - starting with the verify read below - knocks with the old key.
              if (const auto block = canmatik::mx5::find_security_block(image))
              {
                  std::vector<uint8_t> now(block->salt.begin(), block->salt.end());
                  if (now != session.unlocked_salt())
                  {
                      log_.line("the ECU password is now \"%s\"", std::string(now.begin(), now.end()).c_str());
                  }
                  learn_salt(std::move(now));
              }
              set_progress(1.0);

              if (!verify)
              {
                  session.disconnect();
                  set_status(tr("status.write.accepted"));
                  show_message(tr("msg.write.done"), tr("msg.write.unverified"), MsgKind::Problem);
                  return;
              }

              // Waiting for the reboot, reading back and comparing lives in
              // Mx5Session so the CLI, this GUI and MX-5 Studio all verify the
              // same way (and all skip the _WDS unit the loader never writes).
              set_progress(0.0);
              set_status(tr("status.waiting.restart"));
              auto verified = session.verify_written(image,
                                                     [this](const Progress& p)
                                                     {
                                                         set_progress(p.fraction());
                                                         set_status("Verifying - " + friendly_stage(p.stage));
                                                         return !cancel_.load();
                                                     });
              session.disconnect();
              if (!verified)
              {
                  log_.line("verify failed: %s", verified.error().c_str());
                  set_status(tr("status.write.byhand"));
                  show_message(tr("msg.write.done"), describe_failure(verified.error()), MsgKind::Problem);
                  return;
              }
              if (verified->matches)
              {
                  set_status(tr("status.verified"));
                  show_message(tr("msg.write.done"), tr("msg.write.verified"), MsgKind::Info);
              }
              else
              {
                  set_status(tr("status.verify.mismatch"));
                  char buf[192];
                  std::snprintf(buf, sizeof(buf), "%s\n%zu byte(s) differ, first at 0x%05X", tr("msg.write.mismatch"),
                                verified->differing, static_cast<unsigned>(verified->first_difference));
                  show_message(tr("msg.write.failed"), buf, MsgKind::Problem);
              }
          });
}

bool App::draw_salt_boxes(const char* id, char* buf)
{
    bool changed = false;
    int focus = -1; // box to jump to once a character lands in the one before it

    ImGui::PushID(id);
    const float box = ImGui::GetFrameHeight();
    for (int i = 0; i < kSaltLen; ++i)
    {
        if (i != 0)
        {
            ImGui::SameLine(0.0f, 6.0f);
        }
        if (focus == i)
        {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::PushID(i);
        char cell[2] = {buf[i], '\0'};
        // InputText has no centre alignment, but it starts drawing at
        // FramePadding.x - so padding by half the width the character does not
        // fill puts it in the middle of the box. The font is proportional, so
        // the glyph is measured rather than assumed.
        const float glyph = ImGui::CalcTextSize(cell).x;
        float pad = (box - glyph) * 0.5f;
        // An empty box has no glyph, so half the width on each side would leave
        // the text area exactly zero wide. That is a degenerate rect, and it
        // takes the whole frame's draw list with it - the window renders blank.
        // Always leave room for the caret.
        const float max_pad = (box - 4.0f) * 0.5f;
        pad = pad > max_pad ? max_pad : pad;
        pad = pad > 0.0f ? pad : 0.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad, ImGui::GetStyle().FramePadding.y));

        ImGui::SetNextItemWidth(box);
        const bool edited =
            ImGui::InputText("##c", cell, sizeof(cell),
                             ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_AutoSelectAll,
                             printable_ascii_only);
        ImGui::PopStyleVar();
        if (edited)
        {
            buf[i] = cell[0];
            buf[kSaltLen] = '\0';
            changed = true;
            if (cell[0] != '\0' && i + 1 < kSaltLen)
            {
                focus = i + 1; // typing runs left to right without reaching for the mouse
            }
        }
        ImGui::PopID();
    }
    ImGui::PopID();
    return changed;
}

void App::draw_device_panel()
{
    ImGui::SeparatorText(tr("ecu.header"));
    // Only worth saying when it is bad news; the working case is just noise.
    if (!provider_)
    {
        ImGui::TextColored(ImVec4(0.90f, 0.70f, 0.35f, 1.0f), "%s", provider_note_.c_str());
    }

    ImGui::BeginDisabled(busy_.load());
    // Refresh sits beside the picker and must stay reachable when the list is
    // empty - that is exactly when it is needed.
    const float refresh_w = ImGui::CalcTextSize(tr("ecu.refresh")).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const float picker_w = ImGui::GetContentRegionAvail().x - refresh_w - ImGui::GetStyle().ItemSpacing.x;

    ImGui::TextUnformatted(tr("ecu.adapter"));
    if (devices_.empty())
    {
        ImGui::BeginDisabled(true);
        ImGui::SetNextItemWidth(picker_w);
        int none = 0;
        const char* empty[] = {tr("ecu.none")};
        ImGui::Combo("##adapter", &none, empty, 1);
        ImGui::EndDisabled();
    }
    else
    {
        std::vector<const char*> names;
        names.reserve(devices_.size());
        for (const auto& d : devices_)
        {
            names.push_back(d.name.c_str());
        }
        ImGui::SetNextItemWidth(picker_w);
        ImGui::Combo("##adapter", &device_, names.data(), static_cast<int>(names.size()));
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("ecu.refresh")))
    {
        refresh_devices();
    }

    ImGui::TextUnformatted(tr("ecu.password"));
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", tr("ecu.password.help"));
    }
    if (draw_salt_boxes("ecupassword", ecu_salt_))
    {
        save_settings();
    }
    ImGui::EndDisabled();
}

void App::draw_rom_panel()
{
    ImGui::SeparatorText(tr("rom.header"));
    ImGui::BeginDisabled(busy_.load());
    if (ImGui::Button(tr("rom.browse")))
    {
        const std::string p = file_dialog(false, "Open a ROM image", nullptr);
        if (!p.empty())
        {
            load_rom(p);
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(rom_.empty() || rom_path_.empty() || !rom_dirty_);
    if (ImGui::Button(tr("rom.save")))
    {
        save_rom(rom_path_);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(rom_.empty());
    if (ImGui::Button(tr("rom.saveas")))
    {
        const std::string p = file_dialog(true, "Save the ROM image", rom_path_.c_str());
        if (!p.empty())
        {
            save_rom(p);
        }
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    if (rom_.empty())
    {
        ImGui::TextDisabled("%s", tr("rom.none"));
        return;
    }
    ImGui::TextWrapped("%s", rom_path_.c_str());
    if (rom_dirty_)
    {
        ImGui::TextColored(ImVec4(0.85f, 0.45f, 0.10f, 1.0f), "%s", tr("rom.modified"));
    }
    if (rom_checksums_ok_)
    {
        ImGui::TextColored(ImVec4(0.55f, 0.78f, 0.55f, 1.0f), "%s", rom_summary_.c_str());
    }
    else
    {
        ImGui::TextColored(ImVec4(0.90f, 0.70f, 0.35f, 1.0f), "%s", rom_summary_.c_str());
    }

    // The password is part of what this ROM IS, and knowing it is what stops a
    // write locking you out of the ECU. It belongs on screen, not behind a button.
    ImGui::TextDisabled("%s:", tr("rom.password"));
    ImGui::SameLine();
    if (rom_password_.empty())
    {
        ImGui::TextDisabled("%s", tr("rom.password.none"));
    }
    else
    {
        ImGui::TextUnformatted(rom_password_.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)", tr(rom_password_stock_ ? "rom.password.stock" : "rom.password.custom"));
    }
}

void App::draw_actions_panel()
{
    const bool idle = !busy_.load();
    const bool have_rom = rom_.size() == canmatik::mx5::kNcRomSize;

    // Widths are relative: a translated label is a different length in every
    // language, and fixed pixels clipped the Russian buttons.
    const float full = ImGui::GetContentRegionAvail().x;
    const float half = (full - ImGui::GetStyle().ItemSpacing.x) * 0.5f;

    ImGui::SeparatorText(tr("tools.header"));
    ImGui::BeginDisabled(!idle || rom_.empty());
    if (ImGui::Button(tr("tools.fix"), ImVec2(full, 0)))
    {
        do_fix_checksums();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("%s", tr("tools.fix.help"));
    }

    ImGui::TextUnformatted(tr("tools.newpassword"));
    (void)draw_salt_boxes("newpassword", new_salt_);
    if (ImGui::Button(tr("tools.set"), ImVec2(half, 0)))
    {
        do_set_key();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("tools.reset"), ImVec2(half, 0)))
    {
        do_reset_key();
    }
    ImGui::EndDisabled();

    ImGui::SeparatorText(tr("ecu.header"));
    ImGui::BeginDisabled(!idle);
    if (ImGui::Button(tr("action.read"), ImVec2(full, 34)))
    {
        if (ready_to_talk())
        {
            do_read();
        }
    }
    ImGui::EndDisabled();

    ImGui::Checkbox(tr("action.fixfirst"), &fix_before_write_);
    ImGui::Checkbox(tr("action.verify"), &verify_after_write_);
    ImGui::Checkbox(tr("action.confirm"), &confirm_write_);

    ImGui::BeginDisabled(!idle || !have_rom || !confirm_write_);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.11f, 0.13f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.70f, 0.14f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.80f, 0.18f, 0.20f, 1.0f));
    if (ImGui::Button(tr("action.write"), ImVec2(full, 34)))
    {
        if (ready_to_talk())
        {
            write_popup_ = true;
        }
    }
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();

    if (write_popup_)
    {
        ImGui::OpenPopup("##write_warning");
        write_popup_ = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    const ImVec4 warn_accent(0.72f, 0.45f, 0.02f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, warn_accent);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
    if (ImGui::BeginPopupModal("##write_warning", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, warn_accent);
        ImGui::PushStyleColor(ImGuiCol_Separator, warn_accent);
        ImGui::SeparatorText(tr("warn.title"));
        ImGui::PopStyleColor(2);

        ImGui::PushTextWrapPos(420.0f);
        ImGui::TextUnformatted(tr("warn.body"));

        // The image carries its own SecurityAccess password, and after the write
        // the ECU answers to that one instead. Say so while there is still a
        // choice: an operator who does not know it cannot get back in.
        if (!rom_password_.empty() && salt_complete(ecu_salt_) && rom_password_ != std::string(ecu_salt_))
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg), tr("warn.password"), ecu_salt_, rom_password_.c_str());
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, warn_accent);
            ImGui::TextUnformatted(msg);
            ImGui::PopStyleColor();
        }
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        centred_button_pos(120.0f);
        if (ImGui::Button(tr("warn.ok"), ImVec2(120, 0)))
        {
            ImGui::CloseCurrentPopup();
            do_write();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

// The current fraction, with the erase interpolated: it reports no bytes, so
// without this the bar would sit still for 19 s and then jump.
double App::shown_progress() const
{
    if (!erasing_.load())
    {
        return progress_.load();
    }
    const long long now =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    const double secs = static_cast<double>(now - erase_started_ms_.load()) / 1000.0;
    const double done = secs / kEraseSeconds > 1.0 ? 1.0 : secs / kEraseSeconds;
    return kEraseBase + (kProgramBase - kEraseBase) * done;
}

void App::draw_progress()
{
    std::string status;
    {
        std::lock_guard<std::mutex> lock(status_mu_);
        status = status_;
    }
    ImGui::SeparatorText(tr("status.header"));
    ImGui::TextDisabled("%s", status.c_str());
}

// While something is running this is the whole interface: what it is doing, how
// far along, and the last few lines of the log so a long write visibly moves.
void App::draw_progress_popup()
{
    if (busy_.load() && !progress_open_)
    {
        ImGui::OpenPopup("##progress");
        progress_open_ = true;
    }
    if (!progress_open_)
    {
        return;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(560.0f, 0.0f), ImGuiCond_Always);
    if (ImGui::BeginPopupModal("##progress", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                                          ImGuiWindowFlags_NoMove))
    {
        std::string status;
        {
            std::lock_guard<std::mutex> lock(status_mu_);
            status = status_;
        }

        ImGui::SeparatorText(action_.c_str());
        ImGui::TextUnformatted(status.c_str());
        ImGui::Spacing();
        ImGui::ProgressBar(static_cast<float>(shown_progress()), ImVec2(-FLT_MIN, 24));
        ImGui::Spacing();

        // The tail of the log: block addresses and checksums as they go by.
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
        ImGui::BeginChild("##progresslog", ImVec2(-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 6.0f),
                          ImGuiChildFlags_Borders);
        std::size_t at = log_cache_.size();
        for (int line = 0; line < 6 && at != 0; ++line)
        {
            const std::size_t nl = log_cache_.find_last_of('\n', at - 1);
            at = (nl == std::string::npos) ? 0 : nl;
            if (at == 0)
            {
                break;
            }
        }
        ImGui::TextUnformatted(log_cache_.c_str() + at);
        ImGui::SetScrollHereY(1.0f);
        ImGui::EndChild();
        ImGui::PopStyleColor();

        if (cancellable_.load())
        {
            ImGui::Spacing();
            centred_button_pos(140.0f);
            if (ImGui::Button(tr("action.cancel"), ImVec2(140, 0)))
            {
                cancel_.store(true);
                log_.line("cancelling at the operator's request");
            }
        }

        if (!busy_.load())
        {
            progress_open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void App::draw_log()
{
    ImGui::SeparatorText(tr("log.header"));
    if (ImGui::Button(tr("log.copy")))
    {
        ImGui::SetClipboardText(log_cache_.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("log.clear")))
    {
        log_.clear();
    }
    ImGui::SameLine();
    ImGui::Checkbox(tr("log.follow"), &log_follow_);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", tr("log.file"));

    if (log_.take_dirty())
    {
        log_cache_ = log_.snapshot();
        log_lines_ = 1 + std::count(log_cache_.begin(), log_cache_.end(), '\n');
    }

    // Own the scrolling instead of leaving it to InputTextMultiline. Its child
    // clamps a scroll request against the content size measured LAST frame, so
    // aiming at the bottom always landed a line short; re-aiming every frame
    // fixed that but pinned the view, which is why scrolling up did not work.
    //
    // Here the text box is made as tall as the text and put inside our own
    // scrolling child, so this child does the scrolling and its extent is right
    // on the frame the line arrives. Selection and Ctrl+C still work because it
    // is still a read-only InputText.
    // The child is styled as the text box and the InputText inside it draws no
    // frame of its own, so the two read as one control.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::BeginChild("##logscroll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);

    // Follow only while the reader is at the bottom. Scroll up and the log stops
    // chasing; scroll back down and it picks up again.
    const bool at_bottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 2.0f;

    // As tall as the text, but never shorter than the pane: a short log should
    // fill the box rather than leave it hanging half empty.
    const float text_h = std::max(ImGui::GetContentRegionAvail().y,
                               static_cast<float>(log_lines_) * ImGui::GetTextLineHeight() +
                                   ImGui::GetStyle().FramePadding.y * 2.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::InputTextMultiline("##log", log_cache_.data(), log_cache_.size() + 1, ImVec2(-FLT_MIN, text_h),
                              ImGuiInputTextFlags_ReadOnly);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    if (log_follow_ && at_bottom)
    {
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void App::load_settings()
{
    // First run: follow the Windows display language when we have it.
    {
        wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
        if (GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH) > 0)
        {
            char code[8]{};
            for (int i = 0; i < 7 && locale[i] != L'\0' && locale[i] != L'-'; ++i)
            {
                code[i] = static_cast<char>(locale[i]);
            }
            for (int i = 0; i < language_count(); ++i)
            {
                if (std::string(code) == languages()[i].code)
                {
                    set_language(i);
                }
            }
        }
    }

    std::ifstream f(exe_dir() + "\\mx5rw.ini");
    std::string line;
    while (std::getline(f, line))
    {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
        {
            line.pop_back();
        }
        if (line.rfind("license_accepted=", 0) == 0)
        {
            license_accepted_ = line.substr(17) == "1";
        }
        else if (line.rfind("ecu_password=", 0) == 0)
        {
            std::snprintf(ecu_salt_, sizeof(ecu_salt_), "%s", line.substr(13).c_str());
        }
        else if (line.rfind("language=", 0) == 0)
        {
            const std::string code = line.substr(9);
            for (int i = 0; i < language_count(); ++i)
            {
                if (code == languages()[i].code)
                {
                    set_language(i);
                }
            }
        }
    }
}

void App::save_settings()
{
    std::ofstream f(exe_dir() + "\\mx5rw.ini", std::ios::trunc);
    f << "license_accepted=" << (license_accepted_ ? 1 : 0) << "\n";
    f << "language=" << languages()[current_language()].code << "\n";
    f << "ecu_password=" << ecu_salt_ << "\n";
}

void App::draw_language_picker()
{
    std::vector<const char*> names;
    names.reserve(static_cast<std::size_t>(language_count()));
    for (int i = 0; i < language_count(); ++i)
    {
        names.push_back(languages()[i].name);
    }
    // A drawn globe, not the word "Language": the label would have to be read in
    // a language the person may not know yet, which is the one moment a written
    // label cannot help. Drawn rather than a glyph because the font is loaded
    // with Latin and Cyrillic only - a globe emoji would come out as a box.
    // Centre it on the combo's frame height, not the text height: the frame is
    // taller by two lots of FramePadding, so measuring against the text alone
    // leaves the globe riding above the box it belongs to.
    const float frame = ImGui::GetFrameHeight();
    const float r = ImGui::GetTextLineHeight() * 0.42f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 centre(origin.x + r + 1.0f, origin.y + frame * 0.5f);
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddCircle(centre, r, ink, 0, 1.3f);
    draw->AddLine(ImVec2(centre.x - r, centre.y), ImVec2(centre.x + r, centre.y), ink, 1.1f);
    draw->AddEllipse(centre, ImVec2(r * 0.48f, r), ink, 0.0f, 0, 1.1f);
    ImGui::Dummy(ImVec2(r * 2.0f + 6.0f, frame));
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", tr("ui.language"));
    }
    ImGui::SameLine();

    int cur = current_language();
    ImGui::SetNextItemWidth(160);
    if (ImGui::Combo("##language", &cur, names.data(), language_count()))
    {
        set_language(cur);
        save_settings();
    }
}

void App::draw_license_gate()
{
    static const std::string text(reinterpret_cast<const char*>(canmatik::mx5::embedded::mx5_license),
                                  canmatik::mx5::embedded::mx5_license_size);

    draw_language_picker();
    ImGui::SeparatorText(tr("license.title"));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(tr("license.intro"));
    ImGui::TextUnformatted(tr("license.contact"));
    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.68f, 0.09f, 0.11f, 1.0f), "%s", tr("license.warning"));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    const float controls = ImGui::GetFrameHeightWithSpacing() * 2.0f + 12.0f;
    ImGui::InputTextMultiline("##license_text", const_cast<char*>(text.c_str()), text.size() + 1,
                              ImVec2(-1, ImGui::GetContentRegionAvail().y - controls), ImGuiInputTextFlags_ReadOnly);

    ImGui::Checkbox(tr("license.accept"), &license_checkbox_);
    ImGui::BeginDisabled(!license_checkbox_);
    if (ImGui::Button(tr("license.continue"), ImVec2(160, 0)))
    {
        license_accepted_ = true;
        save_settings();
        log_.line("licence accepted");
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("license.quit"), ImVec2(120, 0)))
    {
        PostQuitMessage(0);
    }
}

// Keys to try, in order: what the field says, then the password inside the
// loaded ROM, then the factory key. The ROM's own password matters twice:
// after writing that ROM the ECU uses it, and when the ECU already runs a ROM
// like the one loaded, the field may simply be out of date.
std::vector<std::vector<uint8_t>> App::key_candidates() const
{
    std::vector<std::vector<uint8_t>> out;
    const auto add = [&out](std::vector<uint8_t> salt)
    {
        if (salt.empty() || std::find(out.begin(), out.end(), salt) != out.end())
        {
            return;
        }
        out.push_back(std::move(salt));
    };
    if (salt_complete(ecu_salt_))
    {
        add(salt_bytes(ecu_salt_));
        // A password typed in full is an instruction, not a hint: try it and
        // nothing else, so a wrong one fails plainly instead of being papered
        // over by a fallback that happens to work.
        return out;
    }
    if (!rom_.empty())
    {
        if (const auto block = canmatik::mx5::find_security_block(rom_))
        {
            add(std::vector<uint8_t>(block->salt.begin(), block->salt.end()));
        }
    }
    add({0x4D, 0x61, 0x7A, 0x64, 0x41}); // MazdA
    return out;
}

// Called on the worker. The field belongs to the UI thread, so the value waits
// in pending_salt_ until draw() picks it up.
void App::learn_salt(std::vector<uint8_t> salt)
{
    if (salt.empty())
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(pending_mu_);
        pending_salt_.assign(salt.begin(), salt.end());
    }
    pending_salt_ready_.store(true);
}

void App::take_pending_salt()
{
    if (!pending_salt_ready_.load())
    {
        return;
    }
    std::string salt;
    {
        std::lock_guard<std::mutex> lock(pending_mu_);
        salt = pending_salt_;
    }
    pending_salt_ready_.store(false);
    if (salt != ecu_salt_)
    {
        std::snprintf(ecu_salt_, sizeof(ecu_salt_), "%s", salt.c_str());
        log_.line("ECU password field set to \"%s\"", ecu_salt_);
        save_settings();
    }
}

void App::show_message(const std::string& title, const std::string& body, MsgKind kind)
{
    {
        std::lock_guard<std::mutex> lock(message_mu_);
        message_title_ = title;
        message_body_ = body;
        message_kind_ = kind;
    }
    message_pending_.store(true);
}

// Put the next button in the middle of the dialog, where every other dialog on
// this desktop puts it.
void App::centred_button_pos(float width)
{
    ImGui::SetCursorPosX((ImGui::GetWindowSize().x - width) * 0.5f);
}

void App::draw_message_popup()
{
    if (progress_open_)
    {
        return; // let the progress modal close first; the result waits a frame
    }
    if (message_pending_.exchange(false))
    {
        message_open_ = true;
        ImGui::OpenPopup("##message");
    }
    if (!message_open_)
    {
        return;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->GetCenter().x, vp->GetCenter().y), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    std::string title, body;
    MsgKind kind = MsgKind::Info;
    {
        std::lock_guard<std::mutex> lock(message_mu_);
        title = message_title_;
        body = message_body_;
        kind = message_kind_;
    }
    // Amber says "this needs you", green says "this went fine".
    const ImVec4 accent = kind == MsgKind::Problem ? ImVec4(0.72f, 0.45f, 0.02f, 1.0f)
                                                   : ImVec4(0.11f, 0.48f, 0.17f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, accent);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
    if (ImGui::BeginPopupModal("##message", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, accent);
        ImGui::PushStyleColor(ImGuiCol_Separator, accent);
        ImGui::SeparatorText(title.c_str());
        ImGui::PopStyleColor(2);

        ImGui::PushTextWrapPos(420.0f);
        ImGui::TextUnformatted(body.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        centred_button_pos(120.0f);
        if (ImGui::Button(tr("warn.ok"), ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            message_open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void App::take_pending_rom()
{
    if (!pending_ready_.load())
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(pending_mu_);
        rom_ = std::move(pending_rom_);
        rom_path_ = pending_path_;
        pending_rom_.clear();
    }
    pending_ready_.store(false);
    describe_rom();
    log_bad_checksums();
}

void App::draw()
{
    take_pending_rom();
    take_pending_salt();
    draw_progress_popup();
    draw_message_popup();

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("mx5rw", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus);

    if (!license_accepted_)
    {
        draw_license_gate();
        ImGui::End();
        return;
    }

    ImGui::BeginChild("left", ImVec2(430, 0), ImGuiChildFlags_Border);
    draw_language_picker();
    draw_device_panel();
    draw_rom_panel();
    draw_actions_panel();
    draw_progress();
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("right", ImVec2(0, 0), ImGuiChildFlags_Border);
    draw_log();
    ImGui::EndChild();

    ImGui::End();
}

} // namespace mx5gui
