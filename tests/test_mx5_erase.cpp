/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
 */

#include "mx5/mx5_flash.h"
#include "mx5/mx5_write.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "cansdk/channel.h"
#include "flash.h"
#include "mx5/mx5_readfast.h"
#include "mx5/mx5_rom.h"
#include "mx5rw/capturing_channel.h"

namespace
{

class ScriptedChannel final : public cansdk::IChannel
{
public:
    std::size_t fail_transfer = 0;
    std::size_t request_count = 0;
    std::size_t transfer_count = 0;
    bool transfer_exit_sent = false;

    enum class Who
    {
        None,
        Parked,
        Streaming,
        Bootloader,
        Application,
        Silent,
    };
    Who who = Who::None;
    uint32_t bb_words[canmatik::mx5::kBbWords] = {};
    uint32_t uploaded_mode = 0xFFFFFFFF;
    std::size_t bb_reads = 0;

    // Refuse this many sendKey attempts with 7F 27 35 before accepting one, so a
    // caller with several key candidates can be seen walking through them.
    int reject_keys = 0;
    int keys_seen = 0;

    bool sequenced = false;
    uint8_t stale_bsc = 0;
    std::size_t stale_times = 0;
    std::size_t stale_answers = 0;
    uint8_t swap_bsc = 0;
    std::size_t swap_times = 0;
    std::size_t swap_answers = 0;
    std::size_t program_blocks = 0;
    bool bsc_in_order = true;
    bool sums_ok = true;
    uint8_t expect_bsc_ = 1;
    uint32_t last_sum_ = 0;

    static uint32_t sum_words(const uint8_t* p, std::size_t n)
    {
        uint32_t s = 0;
        for (std::size_t i = 0; i + 4 <= n; i += 4)
        {
            s += (uint32_t(p[i]) << 24) | (uint32_t(p[i + 1]) << 16) | (uint32_t(p[i + 2]) << 8) | p[i + 3];
        }
        return s;
    }

    void open(uint32_t, cansdk::BusProtocol = cansdk::BusProtocol::CAN) override
    {
    }
    void close() override
    {
    }
    [[nodiscard]] std::vector<cansdk::CanFrame> read(uint32_t) override
    {
        return {};
    }
    void write(const cansdk::CanFrame&) override
    {
    }
    void setFilter(uint32_t, uint32_t) override
    {
    }
    void clearFilters() override
    {
    }
    [[nodiscard]] bool isOpen() const override
    {
        return true;
    }
    [[nodiscard]] bool supportsHwIsoTp() const override
    {
        return true;
    }

    [[nodiscard]] cansdk::Result<void> sendHwIsoTp(uint32_t, uint32_t, const std::vector<uint8_t>& pdu) override
    {
        request_ = pdu;
        ++request_count;
        if (!pdu.empty() && pdu[0] == 0x36)
        {
            ++transfer_count;
            if (transfer_count == 1 && pdu.size() >= 13)
            {
                uploaded_mode =
                    (uint32_t(pdu[9]) << 24) | (uint32_t(pdu[10]) << 16) | (uint32_t(pdu[11]) << 8) | pdu[12];
            }
        }
        if (!pdu.empty() && pdu[0] == 0x37)
        {
            transfer_exit_sent = true;
        }
        return {};
    }

    [[nodiscard]] cansdk::Result<std::vector<uint8_t>> recvHwIsoTp(uint32_t) override
    {
        if (request_.empty())
        {
            return cansdk::Result<std::vector<uint8_t>>::error("test received without a request");
        }

        if (who == Who::Silent)
        {
            return cansdk::Result<std::vector<uint8_t>>::error("ISO-TP read timeout");
        }
        if (who == Who::Streaming)
        {
            return std::vector<uint8_t>{0x7F, request_[0], 0x11};
        }
        if (who == Who::Parked)
        {
            if (request_[0] == 0x22 && request_.size() >= 2 && request_[1] < canmatik::mx5::kBbWords)
            {
                ++bb_reads;
                const uint32_t w = bb_words[request_[1]];
                return std::vector<uint8_t>{0x62,      request_[1], uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8),
                                            uint8_t(w)};
            }
            if (request_[0] == 0x37)
            {
                return std::vector<uint8_t>{0x77};
            }
            return std::vector<uint8_t>{0x7F, request_[0], 0x11};
        }
        if ((who == Who::Bootloader || who == Who::Application) && request_[0] == 0x22)
        {
            return std::vector<uint8_t>{0x7F, 0x22, 0x11};
        }
        if (request_[0] == 0x23)
        {
            if (who == Who::Application)
            {
                return std::vector<uint8_t>{0x63, 0x00, 0x00, 0x00, 0x00};
            }
            return std::vector<uint8_t>{0x7F, 0x23, 0x11};
        }

        switch (request_[0])
        {
        case 0x3E:
            return std::vector<uint8_t>{0x7E, 0x01};
        case 0x10:
            return std::vector<uint8_t>{0x50, 0x85};
        case 0x27:
            if (request_.size() > 1 && request_[1] == 0x01)
            {
                return std::vector<uint8_t>{0x67, 0x01, 0x5C, 0xBE, 0x79};
            }
            ++keys_seen;
            if (reject_keys > 0)
            {
                --reject_keys;
                return std::vector<uint8_t>{0x7F, 0x27, 0x35}; // invalidKey
            }
            return std::vector<uint8_t>{0x67, 0x02};
        case 0xB1:
            return std::vector<uint8_t>{0xF1, 0x00, 0xB2, 0x00, 0x00, 0x00, 0x01};
        case 0x34:
            return std::vector<uint8_t>{0x74};
        case 0x36:
            if (fail_transfer != 0 && transfer_count == fail_transfer)
            {
                return std::vector<uint8_t>{0x7F, 0x36, 0x72};
            }
            if ((who == Who::Bootloader || who == Who::Application) && transfer_count == 6)
            {

                who = Who::Parked;
            }
            if (sequenced && transfer_count > 6)
            {

                if (request_.size() != 6 + 0x400)
                {
                    return cansdk::Result<std::vector<uint8_t>>::error("sequenced 36 must be 6 + 0x400 bytes");
                }
                const uint8_t bsc = request_[1];
                const uint32_t sent = (uint32_t(request_[2]) << 24) | (uint32_t(request_[3]) << 16) |
                                      (uint32_t(request_[4]) << 8) | request_[5];
                const uint32_t sum = sum_words(request_.data() + 6, 0x400);
                if (bsc == stale_bsc && stale_answers < stale_times)
                {
                    ++stale_answers;
                    return std::vector<uint8_t>{0x76, uint8_t(bsc - 1)};
                }
                if (bsc == swap_bsc && swap_answers < swap_times)
                {
                    ++swap_answers;
                    return std::vector<uint8_t>{0x7F,
                                                0x36,
                                                0x74,
                                                uint8_t(last_sum_ >> 24),
                                                uint8_t(last_sum_ >> 16),
                                                uint8_t(last_sum_ >> 8),
                                                uint8_t(last_sum_)};
                }
                if (bsc != expect_bsc_)
                {
                    bsc_in_order = false;
                }
                if (sent != sum)
                {
                    sums_ok = false;
                }
                expect_bsc_ = uint8_t(bsc + 1);
                last_sum_ = sum;
                ++program_blocks;
                return std::vector<uint8_t>{0x76, bsc};
            }
            return std::vector<uint8_t>{0x76};
        case 0x37:
            return std::vector<uint8_t>{0x77};
        default:
            return cansdk::Result<std::vector<uint8_t>>::error("unexpected service in test");
        }
    }

private:
    std::vector<uint8_t> request_;
};

int failures = 0;

void expect(bool condition, const std::string& message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

std::vector<uint8_t> external_test_sbl()
{

    return {
        0x4E, 0x43, 0x53, 0x42, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
}

std::vector<uint8_t> sequenced_test_sbl()
{

    std::vector<uint8_t> sbl = external_test_sbl();
    sbl.insert(sbl.end(), {0x53, 0x45, 0x51, 0x32});
    return sbl;
}

canmatik::mx5::WriteReport run_erase(ScriptedChannel& channel, canmatik::mx5::Mx5Writer::Progress progress = {})
{
    std::vector<uint8_t> image(canmatik::mx5::kNcRomSize, 0xFF);
    canmatik::mx5::Mx5Writer writer(channel);
    return writer.erase_block(image, external_test_sbl(), canmatik::mx5::sbl_erase_bases().back(), std::move(progress));
}

void write_be32(std::vector<uint8_t>& bytes, std::size_t at, uint32_t value)
{
    bytes[at + 0] = static_cast<uint8_t>(value >> 24);
    bytes[at + 1] = static_cast<uint8_t>(value >> 16);
    bytes[at + 2] = static_cast<uint8_t>(value >> 8);
    bytes[at + 3] = static_cast<uint8_t>(value);
}

std::vector<uint8_t> valid_test_image()
{
    std::vector<uint8_t> image(canmatik::mx5::kNcRomSize, 0xFF);
    const std::size_t table = canmatik::mx5::kNcChecksumTableBegin;
    write_be32(image, table + 0, 0x2000);
    write_be32(image, table + 4, 0x2003);
    write_be32(image, table + 8, canmatik::mx5::checksum_range(image, 0x2000, 0x2004));
    return image;
}

void test_febs_mapping()
{
    static constexpr uint32_t kBases[FLASH_NUM_ERASE_BLOCKS] = {
        0x002000, 0x003000, 0x004000, 0x005000, 0x006000, 0x007000, 0x008000,
        0x020000, 0x040000, 0x060000, 0x080000, 0x0A0000, 0x0C0000, 0x0E0000,
    };

    for (std::size_t i = 0; i < FLASH_NUM_ERASE_BLOCKS; ++i)
    {
        uint32_t febs = 0;
        expect(flash_erase_febs(kBases[i], &febs) == 0, "known erase base must be accepted");
        expect(febs == i + 2, "erase base must map to FEBS selector 2..15");
    }

    for (uint32_t invalid : {0x000000u, 0x001000u, 0x002080u, 0x010000u, 0x0FFFFFu, 0x100000u})
    {
        uint32_t febs = 0xFFFFFFFFu;
        expect(flash_erase_febs(invalid, &febs) != 0, "non-base address must be rejected");
        expect(febs == 0xFFFFFFFFu, "rejected address must not produce a selector");
    }
    expect(flash_erase_febs(0x002000u, nullptr) != 0, "null selector output must be rejected");
}

void test_erase_failure_staging()
{
    {
        ScriptedChannel channel;
        channel.fail_transfer = 5;
        const auto report = run_erase(channel);
        expect(!report.ok, "a failed loader-head transfer must fail the erase workflow");
        expect(report.reached == canmatik::mx5::WriteStage::BootBlock, "loader-head failure must remain in BootBlock");
        expect(!report.ecu_may_be_partial, "loader-head failure must be reported non-destructive");
        expect(channel.transfer_count == 5, "loader-head failure must occur on transfer five");
        expect(!channel.transfer_exit_sent, "failure must not send RequestTransferExit");
    }

    {
        ScriptedChannel channel;
        channel.fail_transfer = 6;
        const auto report = run_erase(channel);
        expect(!report.ok, "a failed final loader transfer must fail the erase workflow");
        expect(report.reached == canmatik::mx5::WriteStage::Erase, "final-loader failure must be classified as Erase");
        expect(report.ecu_may_be_partial, "final-loader failure must raise the destructive warning");
        expect(channel.transfer_count == 6, "destructive boundary must be transfer six");
        expect(!channel.transfer_exit_sent, "failure must not send RequestTransferExit");
    }

    {
        ScriptedChannel channel;
        const auto report = run_erase(channel);
        expect(report.ok, "scripted erase workflow must complete");
        expect(report.reached == canmatik::mx5::WriteStage::Done, "successful erase must reach Done");
        expect(!report.ecu_may_be_partial, "successful erase must not report an incomplete operation");
        expect(channel.transfer_count == 6, "0x1800-byte loader must use six 0x400-byte transfers");
        expect(channel.transfer_exit_sent, "successful erase must send RequestTransferExit");
    }

    {
        ScriptedChannel channel;
        std::size_t transfers_at_warning = 0;
        bool saw_pre_erase_warning = false;
        const auto report = run_erase(channel,
                                      [&](const canmatik::mx5::WriteProgress& p)
                                      {
                                          if (!saw_pre_erase_warning && p.stage == canmatik::mx5::WriteStage::Erase)
                                          {
                                              saw_pre_erase_warning = true;
                                              transfers_at_warning = channel.transfer_count;
                                          }
                                          return true;
                                      });
        expect(report.ok, "erase with a progress callback must complete");
        expect(saw_pre_erase_warning, "erase must announce its destructive stage");
        expect(transfers_at_warning == 5, "erase warning must be emitted before the destructive sixth transfer");
    }

    {
        ScriptedChannel channel;
        const auto report = run_erase(channel, [](const canmatik::mx5::WriteProgress& p)
                                      { return p.stage != canmatik::mx5::WriteStage::Erase; });
        expect(!report.ok && report.reached == canmatik::mx5::WriteStage::BootBlock,
               "cancelling at the pre-erase warning must remain non-destructive");
        expect(!report.ecu_may_be_partial, "pre-erase cancellation must report the ECU unchanged");
        expect(channel.transfer_count == 5, "pre-erase cancellation must not send the destructive sixth transfer");
    }
}

void test_image_size_guard()
{
    ScriptedChannel channel;
    canmatik::mx5::Mx5Writer writer(channel);
    const std::vector<uint8_t> short_image(16, 0xFF);
    const auto report = writer.erase_block(short_image, external_test_sbl(), canmatik::mx5::sbl_erase_bases().back());
    expect(!report.ok && report.reached == canmatik::mx5::WriteStage::Idle,
           "short marker source image must be rejected before transport");
    expect(channel.request_count == 0, "short image rejection must not touch the ECU");
}

void test_block_size_guard()
{
    for (std::size_t invalid : {std::size_t{0}, std::size_t{0x600}})
    {
        ScriptedChannel channel;
        std::vector<uint8_t> image(canmatik::mx5::kNcRomSize, 0xFF);
        canmatik::mx5::Mx5Writer writer(channel);
        writer.set_block_size(invalid);
        const auto report = writer.erase_block(image, external_test_sbl(), canmatik::mx5::sbl_erase_bases().back());
        expect(!report.ok && report.reached == canmatik::mx5::WriteStage::Idle,
               "non-0x400 transfer block size must be rejected before staging");
        expect(channel.request_count == 0, "invalid block size must not touch the ECU");
    }
}

void test_stock_loader_failure_staging()
{
    expect(canmatik::mx5::stage_is_destructive(canmatik::mx5::WriteStage::Verify),
           "a failed post-write verification must retain the unsafe-ECU warning");
    expect(canmatik::mx5::stage_is_destructive(canmatik::mx5::WriteStage::Erase),
           "the final loader frame must be classified as destructive erase");

    const std::vector<uint8_t> image = valid_test_image();
    const canmatik::mx5::FlashPlan plan = canmatik::mx5::plan_full(image);
    expect(plan.ok() && canmatik::mx5::checksums_valid(image), "stock-path test image must pass preflight");

    {
        ScriptedChannel channel;
        channel.fail_transfer = 5;
        canmatik::mx5::Mx5Writer writer(channel);
        const auto report = writer.write(image, plan, {}, false);
        expect(!report.ok && report.reached == canmatik::mx5::WriteStage::BootBlock,
               "stock loader-head failure must remain in BootBlock");
        expect(!report.ecu_may_be_partial, "stock loader-head failure must be non-destructive");
    }

    {
        ScriptedChannel channel;
        channel.fail_transfer = 6;
        canmatik::mx5::Mx5Writer writer(channel);
        const auto report = writer.write(image, plan, {}, false);
        expect(!report.ok && report.reached == canmatik::mx5::WriteStage::Erase,
               "stock final-loader failure must be classified as Erase");
        expect(report.ecu_may_be_partial, "stock final-loader failure must raise the destructive warning");
    }
}

void test_live_trace_is_write_through()
{
    ScriptedChannel channel;
    canmatik::mx5studio::CapturingChannel capture(channel);
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "mx5rw-live-trace-regression.asc";
    const std::string path_utf8 = path.string();
    std::error_code ec;
    std::filesystem::remove(path, ec);

    expect(static_cast<bool>(capture.start_live_asc(path_utf8)), "live trace must open");
    const auto sent = capture.sendHwIsoTp(0x7E0, 0x7E8, {0x36, 0xAA});
    const auto received = capture.recvHwIsoTp(10);
    expect(static_cast<bool>(sent) && static_cast<bool>(received), "captured diagnostic exchange must complete");

    std::ifstream f(path);
    std::ostringstream contents;
    contents << f.rdbuf();
    expect(contents.str().find("36 AA") != std::string::npos,
           "live trace must contain the transmitted request before finish_live_asc");
    expect(contents.str().find("76") != std::string::npos,
           "live trace must contain the received response before finish_live_asc");

    f.close();
    expect(static_cast<bool>(capture.finish_live_asc()), "live trace must close cleanly");
    ec.clear();
    std::filesystem::remove(path, ec);
}

void test_read_loader_fails_closed()
{
    using namespace canmatik::mx5;

    // The guard is on what the loader will DO. The embedded blob is mode 0: it
    // erases on its final upload frame, so the generic upload path must refuse
    // it however it is dressed up.
    expect(sbl_mode(embedded_sbl()) == 0, "the embedded loader ships in write mode");
    expect(sbl_mode_touches_flash(embedded_sbl()), "write mode must be treated as flash-touching");

    ScriptedChannel channel;
    Mx5Writer writer(channel);
    expect(!writer.upload_loader(embedded_sbl()), "upload_loader must refuse a flash-touching loader");
    expect(channel.request_count == 0, "the refusal must come before any ECU traffic");

    // Patched to read, the same bytes are safe: no FWE, no erase.
    std::vector<uint8_t> reader_blob = embedded_sbl();
    expect(patch_sbl_start(reader_blob, kMinFlashStart, kSblModeRead), "the read mode must be patchable");
    expect(sbl_mode(reader_blob) == 4, "the patched blob must report read mode");
    expect(!sbl_mode_touches_flash(reader_blob), "read mode must not count as flash-touching");

    // A fast read with no loader at all fails before it says anything.
    ScriptedChannel empty_channel;
    Mx5FastReader reader(empty_channel, {});
    expect(!reader.read_rom(), "a fast read with no loader must fail");
    expect(empty_channel.request_count == 0, "a missing loader must fail before ECU traffic");
}

void fill_record(ScriptedChannel& channel, uint32_t source)
{
    using namespace canmatik::mx5;
    channel.bb_words[kBbMagic] = kBbMagicValue;
    channel.bb_words[kBbPhase] = 0x12;
    channel.bb_words[kBbAddr] = 0x004000;
    channel.bb_words[kBbFubra] = 7;
    channel.bb_words[kBbVector] = kBbNoVector;
    channel.bb_words[kBbSnapshot] = 0x80A08000u;
    channel.bb_words[kBbSource] = source;
}

void test_post_mortem_parked_loader()
{
    ScriptedChannel channel;
    channel.who = ScriptedChannel::Who::Parked;
    fill_record(channel, canmatik::mx5::kBbSourceLive);
    std::vector<uint8_t> image(canmatik::mx5::kNcRomSize, 0xFF);
    canmatik::mx5::Mx5Writer writer(channel);
    const auto pm = writer.post_mortem(image, external_test_sbl());
    expect(pm.ok, "a parked loader must yield a record");
    expect(pm.state == canmatik::mx5::EcuState::SblParked, "a 62 to the probe means the loader is parked");
    expect(pm.have_record && pm.words[canmatik::mx5::kBbPhase] == 0x12, "the record must be read verbatim");
    expect(channel.transfer_count == 0, "a parked loader must NOT be re-uploaded");
    expect(!channel.transfer_exit_sent, "a parked loader must not be told to reset (partial write)");
    expect(channel.bb_reads == 13, "the liveness probe (22 0B) plus all twelve words must be read");
    const std::string text = canmatik::mx5::describe_post_mortem(pm, 4868);
    expect(text.find("ERASE_CALL") != std::string::npos, "the phase must be named");
    expect(text.find("0x004000") != std::string::npos, "the block address must be shown");
    expect(text.find("live") != std::string::npos, "a live record must be labelled as such");
}

void test_post_mortem_after_watchdog_reset()
{
    ScriptedChannel channel;
    channel.who = ScriptedChannel::Who::Bootloader;
    fill_record(channel, canmatik::mx5::kBbSourcePrimary);
    std::vector<uint8_t> image(canmatik::mx5::kNcRomSize, 0xFF);
    canmatik::mx5::Mx5Writer writer(channel);
    const auto pm = writer.post_mortem(image, external_test_sbl());
    expect(pm.ok, "the boot ROM path must yield the previous record");
    expect(pm.state == canmatik::mx5::EcuState::Bootloader, "7E to TesterPresent means the boot ROM");
    expect(channel.transfer_count == 6, "the loader must be re-uploaded as a full boot block");
    expect(channel.uploaded_mode == canmatik::mx5::kSblModePostMortem, "the re-upload must carry mode 3");
    expect(channel.transfer_exit_sent, "after the dump the PCM is handed back to the boot ROM (37)");
    expect(pm.have_record && pm.words[canmatik::mx5::kBbSource] == canmatik::mx5::kBbSourcePrimary,
           "the previous run's record must be reported with its source");
    const std::string text = canmatik::mx5::describe_post_mortem(pm, 4868);
    expect(text.find("WOVF = 1") != std::string::npos, "a set WOVF must be called out as a watchdog reset");
}

void test_post_mortem_healthy_pcm()
{

    ScriptedChannel channel;
    channel.who = ScriptedChannel::Who::Application;
    fill_record(channel, canmatik::mx5::kBbSourceMirror);

    channel.bb_words[canmatik::mx5::kBbSnapshot] = 0x1F3C8000u;
    std::vector<uint8_t> image(canmatik::mx5::kNcRomSize, 0xFF);
    canmatik::mx5::Mx5Writer writer(channel);
    const auto pm = writer.post_mortem(image, external_test_sbl());
    expect(pm.ok && pm.state == canmatik::mx5::EcuState::Application,
           "a 63 to ReadMemoryByAddress means the application");
    expect(channel.uploaded_mode == canmatik::mx5::kSblModePostMortem && channel.transfer_exit_sent,
           "the application path is the boot-ROM path otherwise");
    const std::string text = canmatik::mx5::describe_post_mortem(pm, 4868);
    expect(text.find("not evidence here") != std::string::npos,
           "WOVF must not be read as evidence after the firmware ran");
    expect(text.find("mirror") != std::string::npos, "a mirror-sourced record must say so");
}

void test_post_mortem_silent_and_streaming()
{
    {
        ScriptedChannel channel;
        channel.who = ScriptedChannel::Who::Silent;
        std::vector<uint8_t> image(canmatik::mx5::kNcRomSize, 0xFF);
        canmatik::mx5::Mx5Writer writer(channel);
        const auto pm = writer.post_mortem(image, external_test_sbl());
        expect(!pm.ok && pm.state == canmatik::mx5::EcuState::Silent, "no answer at all is reported as silent");
        expect(channel.transfer_count == 0, "a silent PCM must not be sent a loader");
    }
    {
        ScriptedChannel channel;
        channel.who = ScriptedChannel::Who::Streaming;
        std::vector<uint8_t> image(canmatik::mx5::kNcRomSize, 0xFF);
        canmatik::mx5::Mx5Writer writer(channel);
        const auto pm = writer.post_mortem(image, external_test_sbl());
        expect(!pm.ok && pm.state == canmatik::mx5::EcuState::SblStreaming,
               "7F 3E from the loader means it is still in its data loop");
        expect(channel.transfer_count == 0, "a live loader must not be re-uploaded");
    }
}

void test_loader_error_decoders()
{
    using namespace canmatik::mx5;

    const std::string exc = "transferData 36 at +0x0: NRC 0x67 (unknown) on service 0x36 [data: 09 FF 81 23]";
    const std::string d = describe_sbl_exception(exc, 4868);
    expect(d.find("vector 9") != std::string::npos, "the exception vector must be decoded");
    expect(d.find("address error") != std::string::npos, "vector 9 must be named");
    expect(d.find("0xFFFF8123") != std::string::npos, "a RAM PC must get its top byte back");
    expect(d.find("+0x123") != std::string::npos, "a PC inside the loader must be given as an image offset");
    expect(describe_fztat_status(exc).empty(), "an exception report must not be read as an FPFR word");

    const std::string fl = "transferData 36 at +0x0: NRC 0x64 (unknown) on service 0x36 [data: 00 00 00 21]";
    const std::string f = describe_fztat_status(fl);
    expect(f.find("EE:") != std::string::npos && f.find("SF:") != std::string::npos, "FPFR bits must be named");
    expect(describe_sbl_exception(fl).empty(), "an FPFR report is not an exception");

    const std::string flash = "NRC 0x67 (x) on service 0x36 [data: 04 00 45 6A]";
    expect(describe_sbl_exception(flash).find("flash 0x0456A") != std::string::npos,
           "a flash PC must be reported as a flash address");

    const std::string verify = "transferData 36 at +0x88800: NRC 0x68 (unknown) on service 0x36 [data: 00 08 A8 05]";
    const std::string v = describe_sbl_verify_failure(verify);
    expect(v.find("0x08A805") != std::string::npos, "the read-back mismatch address must be decoded");
    expect(v.find("did NOT match") != std::string::npos, "a read-back failure must say what it is");
    expect(describe_fztat_status(verify).empty(), "a read-back address must not be read as an FPFR word");
    expect(describe_sbl_exception(verify).empty(), "a read-back failure is not an exception");
    expect(describe_sbl_verify_failure(exc).empty() && describe_sbl_verify_failure(fl).empty(),
           "other loader errors are not read-back failures");
}

void test_sequenced_stream()
{
    using namespace canmatik::mx5;
    expect(sbl_speaks_seq(sequenced_test_sbl()),
           "a blob carrying 'SEQ2' after the NCSB params speaks the sequenced stream");
    {
        std::vector<uint8_t> seq1 = external_test_sbl();
        seq1.insert(seq1.end(), {0x53, 0x45, 0x51, 0x31});
        expect(!sbl_speaks_seq(seq1), "'SEQ1' (counter, no checksum) is not a format the host speaks");
    }
    expect(!sbl_speaks_seq(external_test_sbl()), "a bare NCSB blob takes the raw stream");
    expect(!sbl_speaks_seq({}), "an empty blob takes the raw stream");
    if (!embedded_sbl().empty())
    {
        expect(sbl_speaks_seq(embedded_sbl()), "the built-in loader must advertise the sequenced stream");
    }

    const std::vector<uint8_t> image = valid_test_image();
    const std::size_t blocks = (kNcRomSize - kMinFlashStart) / 0x400;

    {

        ScriptedChannel channel;
        channel.sequenced = true;
        Mx5Writer writer(channel);
        const auto report = writer.write_via_sbl(image, sequenced_test_sbl());
        expect(report.ok && report.reached == WriteStage::Done, "a sequenced write on a clean bus must complete");
        expect(channel.bsc_in_order, "the host must count 36 blocks from 1 and wrap at 0xFF");
        expect(channel.sums_ok, "every block must carry the sum of its own words");
        expect(channel.program_blocks == blocks, "every calibration block must be sent exactly once");
        expect(report.resent_blocks == 0 && report.notes.empty(), "a clean write has nothing to note");
        expect(channel.transfer_exit_sent, "a completed sequenced write must send 37");
    }

    {

        ScriptedChannel channel;
        channel.sequenced = true;
        channel.stale_bsc = 0x2A;
        channel.stale_times = 1;
        Mx5Writer writer(channel);
        const auto report = writer.write_via_sbl(image, sequenced_test_sbl());
        expect(report.ok, "one stale echo must be recovered by re-sending the block");
        expect(channel.stale_answers == 1 && channel.program_blocks == blocks && channel.bsc_in_order,
               "after the re-send the stream must continue in step");
        expect(channel.transfer_count == 6 + blocks + 1, "exactly one extra 36 must go out");
        expect(report.resent_blocks == 1, "the re-send must be counted");
        expect(report.notes.size() == 1 && report.notes[0].find("bsc 0x2A") != std::string::npos &&
                   report.notes[0].find("re-sending") != std::string::npos,
               "the re-send must be logged with its counter");
    }

    {

        ScriptedChannel channel;
        channel.sequenced = true;
        channel.swap_bsc = 0x40;
        channel.swap_times = 1;
        Mx5Writer writer(channel);
        const auto report = writer.write_via_sbl(image, sequenced_test_sbl());
        expect(report.ok, "one stale payload must be recovered by re-sending the block");
        expect(channel.swap_answers == 1 && channel.program_blocks == blocks && channel.bsc_in_order,
               "after the re-send the stream must continue in step");
        expect(report.resent_blocks == 1 && report.notes.size() == 1, "the re-send must be counted and noted");
        expect(!report.notes.empty() && report.notes[0].find("does not add up") != std::string::npos &&
                   report.notes[0].find("PREVIOUS block's data") != std::string::npos,
               "the note must say the loader saw the previous block's data under this counter");
    }

    {

        ScriptedChannel channel;
        channel.sequenced = true;
        channel.stale_bsc = 0x03;
        channel.stale_times = 99;
        Mx5Writer writer(channel);
        const auto report = writer.write_via_sbl(image, sequenced_test_sbl());
        expect(!report.ok && report.reached == WriteStage::Program,
               "a persistent replay must fail the write in Program");
        expect(report.ecu_may_be_partial, "a write abandoned mid-stream leaves the flash partial");
        expect(report.error.find("keeps receiving a stale block") != std::string::npos,
               "the failure must name the cause");
        expect(channel.stale_answers == 4, "re-sends must be bounded (4 sends of the block)");
        expect(report.resent_blocks == 3 && report.notes.size() == 4, "three re-sends, then giving up, all noted");
        expect(!channel.transfer_exit_sent, "an abandoned write must not send 37");
    }

    {

        ScriptedChannel channel;
        Mx5Writer writer(channel);
        const auto report = writer.write_via_sbl(image, external_test_sbl());
        expect(report.ok, "a raw-stream loader must still write");
        expect(channel.transfer_count == 6 + blocks, "the raw stream never re-sends");
    }
}

} // namespace

// The 2026-09-03 bench failure: a ROM with a new password was written, and every
// operation after it kept knocking with the old key - the write path had no
// notion of a salt at all, and the read path knew only one. Now every session
// opener takes a list of candidates and walks it on invalidKey.
void test_key_candidates()
{
    const std::vector<uint8_t> mazda = {0x4D, 0x61, 0x7A, 0x64, 0x41};
    const std::vector<uint8_t> pizda = {'p', 'i', 'z', 'd', 'a'};

    {
        // First candidate rejected, second accepted: unlock succeeds and reports
        // which one the ECU took.
        ScriptedChannel channel;
        channel.reject_keys = 1;
        canmatik::mx5::Mx5Flash flash(channel);
        flash.set_salts({pizda, mazda});
        const auto r = flash.unlock();
        expect(static_cast<bool>(r), "a rejected first key must fall through to the next candidate");
        expect(channel.keys_seen == 2, "exactly two keys must have been offered");
        expect(flash.unlocked_salt() == mazda, "the accepted salt must be reported");
    }
    {
        // Every candidate rejected: the error is the ECU's, and the walk stops at
        // the end of the list - it never invents keys or loops.
        ScriptedChannel channel;
        channel.reject_keys = 10;
        canmatik::mx5::Mx5Flash flash(channel);
        flash.set_salts({pizda, mazda});
        const auto r = flash.unlock();
        expect(!r, "with every candidate refused, unlock must fail");
        expect(r.error().find("NRC 0x35") != std::string::npos, "the failure must carry the ECU's NRC");
        expect(channel.keys_seen == 2, "only the listed candidates may be tried");
    }
    {
        // No candidates set: the factory key, exactly as before.
        ScriptedChannel channel;
        canmatik::mx5::Mx5Flash flash(channel);
        expect(static_cast<bool>(flash.unlock()), "with nothing configured the stock key must still work");
        expect(flash.unlocked_salt() == mazda, "the stock salt must be reported as accepted");
    }
    {
        // The writer carries the candidates into its programming session.
        ScriptedChannel channel;
        channel.sequenced = true;
        channel.reject_keys = 1;
        canmatik::mx5::Mx5Writer writer(channel);
        writer.set_key_salts({pizda, mazda});
        const std::vector<uint8_t> image = valid_test_image();
        (void)writer.write_via_sbl(image, sequenced_test_sbl());
        expect(channel.keys_seen == 2, "the writer must walk its key candidates when opening the session");
        expect(writer.unlocked_salt() == mazda, "the writer must report the salt that opened the session");
    }
}

int main()
{
    test_febs_mapping();
    test_post_mortem_parked_loader();
    test_post_mortem_after_watchdog_reset();
    test_post_mortem_healthy_pcm();
    test_post_mortem_silent_and_streaming();
    test_loader_error_decoders();
    test_sequenced_stream();
    test_key_candidates();
    test_erase_failure_staging();
    test_image_size_guard();
    test_block_size_guard();
    test_stock_loader_failure_staging();
    test_read_loader_fails_closed();
    test_live_trace_is_write_through();

    if (failures != 0)
    {
        std::cerr << failures << " regression check(s) failed\n";
        return 1;
    }
    std::cout << "all erase regression checks passed\n";
    return 0;
}
