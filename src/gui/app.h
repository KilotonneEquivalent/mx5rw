/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "gui/gui_log.h"
#include "mx5/mx5_rom.h"
#include "mx5/mx5_sdk.h"
#include "mx5rw/session.h"

namespace mx5gui
{

void apply_theme();

class App
{
public:
    // The SecurityAccess salt is five bytes in the ROM's security block.
    static constexpr int kSaltLen = 5;

    App();
    ~App();

    void draw();
    [[nodiscard]] bool busy() const
    {
        return busy_.load();
    }

private:
    void draw_license_gate();
    void draw_language_picker();
    bool draw_salt_boxes(const char* id, char* buf);
    void draw_device_panel();
    void draw_rom_panel();
    void draw_actions_panel();
    [[nodiscard]] double shown_progress() const;
    void draw_progress();
    void draw_progress_popup();
    void draw_log();

    void load_settings();
    void save_settings();

    void refresh_devices();
    void load_rom(const std::string& path);
    void save_rom(const std::string& path);
    void describe_rom();
    void log_bad_checksums();
    void take_pending_rom();
    void take_pending_salt();
    // How a dialog should read at a glance: green when it is just telling you
    // something went well, amber when it wants you to do something about it.
    enum class MsgKind
    {
        Info,
        Problem,
    };
    void show_message(const std::string& title, const std::string& body, MsgKind kind);
    static void centred_button_pos(float width);
    void draw_message_popup();
    void learn_salt(std::vector<uint8_t> salt);
    [[nodiscard]] std::vector<std::vector<uint8_t>> key_candidates() const;

    void start(const char* what, std::function<void()> work);
    void join_worker();
    bool ready_to_talk();

    void do_read();
    void do_write();
    void do_fix_checksums();
    void do_set_key();
    void do_reset_key();

    void set_status(const std::string& s);
    void set_progress(double f);

    std::unique_ptr<canmatik::IDeviceProvider> provider_;
    std::string provider_note_;
    std::vector<canmatik::DeviceInfo> devices_;
    int device_ = 0;

    // rom_ belongs to the UI thread. A worker that produces a new image hands it
    // over through pending_* instead of touching rom_ under the UI's feet.
    std::vector<uint8_t> rom_;
    std::string rom_path_;
    std::string rom_summary_;
    bool rom_checksums_ok_ = false;
    // rom_ has edits that are not in the file yet. They vanish on reload, so
    // this has to be visible rather than implied.
    bool rom_dirty_ = false;
    std::string rom_password_;      // the loaded ROM's SecurityAccess salt
    bool rom_password_stock_ = false;

    std::mutex pending_mu_;
    std::vector<uint8_t> pending_rom_;
    std::string pending_path_;
    std::atomic<bool> pending_ready_{false};

    // A password the ECU accepted, or one just written into it, learned on the
    // worker and applied to the field on the UI thread.
    std::string pending_salt_;
    std::atomic<bool> pending_salt_ready_{false};

    // A result the worker wants the operator to actually see. Queued here and
    // opened as a modal by the UI thread: a failure that only reaches the log
    // scrolls away unnoticed.
    std::mutex message_mu_;
    std::string message_title_;
    std::string message_body_;
    MsgKind message_kind_ = MsgKind::Info;
    std::atomic<bool> message_pending_{false};
    bool message_open_ = false;
    // The progress modal owns the screen while an operation runs. A result
    // dialog waits for it to close: ImGui stacks modals, and two at once reads
    // as a bug.
    bool progress_open_ = false;

    // Erase reports no byte progress, so the bar interpolates over the measured
    // duration to keep the whole write monotonic.
    std::atomic<bool> erasing_{false};
    std::atomic<long long> erase_started_ms_{0};
    std::atomic<bool> cancellable_{false};

    // The ECU's SecurityAccess password (the 5-byte salt in its ROM's security
    // block). MazdA from the factory; remembered across runs, and updated to
    // whatever the ECU last accepted or was just written with.
    // Exactly five bytes, so the buffers hold five characters and a terminator:
    // the salt occupies five bytes in the ROM's security block, no more.
    char ecu_salt_[kSaltLen + 1] = "MazdA";
    char new_salt_[kSaltLen + 1] = "";
    bool verify_after_write_ = true;
    bool fix_before_write_ = true;
    bool confirm_write_ = false;

    Log log_;
    std::thread worker_;
    std::atomic<bool> busy_{false};
    std::atomic<bool> cancel_{false};
    std::atomic<double> progress_{0.0};
    std::mutex status_mu_;
    std::string status_ = "idle";
    std::string action_;
    bool log_follow_ = true;
    std::string log_cache_;
    int log_lines_ = 1;

    bool license_accepted_ = false;
    bool license_checkbox_ = false;
    bool write_popup_ = false;
};

} // namespace mx5gui
