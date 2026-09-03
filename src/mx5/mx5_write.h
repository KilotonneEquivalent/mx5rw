/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 * See LICENSE.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "cansdk/isotp.h"
#include "mx5/mx5_sdk.h"
#include "mx5/mx5_plan.h"
#include "mx5/mx5_postmortem.h"
#include "mx5/mx5_rom.h"

namespace canmatik::mx5
{

enum class WriteStage
{
    Idle,
    Session,
    FlashCounter,
    Prepare,
    BootBlock,
    Erase,
    Program,
    Finalise,
    Verify,
    Done,
};

[[nodiscard]] const char* stage_name(WriteStage s);

[[nodiscard]] bool stage_is_destructive(WriteStage s);

struct WriteProgress
{
    WriteStage stage = WriteStage::Idle;
    std::size_t done = 0;
    std::size_t total = 0;
};

struct WriteReport
{
    bool ok = false;
    WriteStage reached = WriteStage::Idle;
    std::string error;
    bool ecu_may_be_partial = false;
    uint32_t flash_counter = 0;
    uint32_t start = 0;
    uint32_t length = 0;
    std::size_t verified_bytes = 0;

    bool needs_power_cycle = false;

    std::string capture_path;

    std::size_t resent_blocks = 0;

    std::vector<std::string> notes;
};

class Mx5Writer
{
public:
    using Progress = std::function<bool(const WriteProgress&)>;

    explicit Mx5Writer(IChannel& channel, cansdk::IsoTpConfig cfg = {0x7E0, 0x7E8});

    [[nodiscard]] Result<uint32_t> read_flash_counter();

    [[nodiscard]] Result<void> request_download();

    [[nodiscard]] Result<void> transfer(const uint8_t* data, std::size_t size, WriteStage stage,
                                        std::size_t progress_base, std::size_t progress_total, const Progress& progress,
                                        bool sequenced = false);

    [[nodiscard]] Result<void> upload_loader(const std::vector<uint8_t>& sbl, const Progress& progress = {});

    [[nodiscard]] Result<void> transfer_exit();

    [[nodiscard]] WriteReport write(const std::vector<uint8_t>& image, const FlashPlan& plan, Progress progress = {},
                                    bool verify = true);

    [[nodiscard]] WriteReport write_via_sbl(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                            Progress progress = {}, uint32_t start = kMinFlashStart);

    [[nodiscard]] WriteReport probe_program(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                            uint32_t address, const std::vector<uint8_t>& data, Progress progress = {});

    [[nodiscard]] WriteReport erase_block(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                          uint32_t block, Progress progress = {});

    [[nodiscard]] PostMortem post_mortem(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl);

    [[nodiscard]] cansdk::IsoTpConfig& config()
    {
        return cfg_;
    }

    [[nodiscard]] std::size_t block_size() const
    {
        return block_size_;
    }
    void set_block_size(std::size_t n)
    {
        block_size_ = n;
    }

    // SecurityAccess key candidates for the programming session, tried in order
    // (see Mx5Flash::set_salts). Without this the writer can only open a session
    // on an ECU that still has the factory password.
    void set_key_salts(std::vector<std::vector<uint8_t>> salts)
    {
        salts_ = std::move(salts);
    }
    // The salt the ECU accepted when the session was opened.
    [[nodiscard]] const std::vector<uint8_t>& unlocked_salt() const
    {
        return unlocked_salt_;
    }

private:
    [[nodiscard]] Result<void> bring_up();

    void begin_events();
    void finish_report(WriteReport& report) const;

    IChannel& channel_;
    cansdk::IsoTpConfig cfg_;
    std::vector<std::vector<uint8_t>> salts_;
    std::vector<uint8_t> unlocked_salt_;
    std::size_t block_size_ = 0x400;
    std::size_t resent_blocks_ = 0;
    std::vector<std::string> notes_;
};

[[nodiscard]] std::vector<uint8_t> embedded_sbl();

[[nodiscard]] const std::vector<uint32_t>& sbl_erase_bases();

[[nodiscard]] uint32_t sbl_start_for(const std::vector<uint8_t>& current, const std::vector<uint8_t>& wanted);

[[nodiscard]] bool patch_sbl_start(std::vector<uint8_t>& sbl, uint32_t start, uint32_t mode = 0);

/// The mode word patched into a loader blob, or -1 if it carries no parameter
/// block. Modes 0 (write), 1 (probe) and 2 (erase) touch flash; 3 (post-mortem)
/// and 4 (read) do not.
[[nodiscard]] int sbl_mode(const std::vector<uint8_t>& sbl);

/// True when the blob is in a mode that can change flash.
[[nodiscard]] bool sbl_mode_touches_flash(const std::vector<uint8_t>& sbl);

[[nodiscard]] bool sbl_speaks_seq(const std::vector<uint8_t>& sbl);

inline constexpr uint32_t kFlashUnit = 0x80;

struct ProbeTarget
{
    uint32_t address = 0;
    uint32_t length = 0;
    std::string reason;
    [[nodiscard]] bool safe() const
    {
        return reason.empty();
    }
};

[[nodiscard]] ProbeTarget check_probe_target(const std::vector<uint8_t>& image, uint32_t address, uint32_t length);

[[nodiscard]] ProbeTarget find_probe_target(const std::vector<uint8_t>& image, uint32_t length = 0);

[[nodiscard]] std::vector<uint8_t> probe_pattern(uint32_t length);

struct ProbeVerdict
{
    bool ok = false;
    uint32_t checked = 0;
    uint32_t first_mismatch = 0;
    uint8_t expected = 0, got = 0;
    bool still_erased = false;
    std::string summary;
};

[[nodiscard]] ProbeVerdict verify_probe(const std::vector<uint8_t>& readback, uint32_t address, uint32_t length);

} // namespace canmatik::mx5
