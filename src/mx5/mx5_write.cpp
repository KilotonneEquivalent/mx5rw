/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 * See LICENSE.
 */

#include "mx5/mx5_write.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include "cansdk/uds_client.h"
#include "mx5/mx5_flash.h"
#include "mx5/mx5_rom.h"

namespace canmatik::mx5
{

namespace embedded
{

extern const unsigned char mx5_sbl[];
extern const unsigned long mx5_sbl_size;
} // namespace embedded

std::vector<uint8_t> embedded_sbl()
{
    return std::vector<uint8_t>(embedded::mx5_sbl, embedded::mx5_sbl + embedded::mx5_sbl_size);
}

const std::vector<uint32_t>& sbl_erase_bases()
{

    static const std::vector<uint32_t> kBases = []
    {
        std::vector<uint32_t> v;
        for (const EraseBlock& b : sh7058_blocks())
        {
            if (b.start >= kMinFlashStart)
            {
                v.push_back(b.start);
            }
        }
        return v;
    }();
    return kBases;
}

uint32_t sbl_start_for(const std::vector<uint8_t>& current, const std::vector<uint8_t>& wanted)
{
    if (current.size() != kNcRomSize || wanted.size() != kNcRomSize)
    {
        return kMinFlashStart;
    }
    std::size_t first = kMinFlashStart;
    while (first < kNcRomSize && current[first] == wanted[first])
    {
        ++first;
    }
    if (first >= kNcRomSize)
    {
        return kMinFlashStart;
    }

    const uint32_t start = snap_to_block(static_cast<uint32_t>(first));
    return start < kMinFlashStart ? kMinFlashStart : start;
}

ProbeTarget check_probe_target(const std::vector<uint8_t>& image, uint32_t address, uint32_t length)
{
    ProbeTarget t{address, length, {}};
    const auto fail = [&](std::string why)
    {
        t.reason = std::move(why);
        return t;
    };
    const auto addr_str = [](uint32_t v)
    {
        char b[16];
        std::snprintf(b, sizeof(b), "0x%05X", v);
        return std::string(b);
    };
    if (length == 0 || (length % kFlashUnit) != 0)
    {
        return fail("length must be a non-zero multiple of " + std::to_string(kFlashUnit) + " bytes");
    }
    if ((address % kFlashUnit) != 0)
    {
        return fail("address must be aligned to the " + std::to_string(kFlashUnit) + "-byte program unit");
    }
    if (image.size() != kNcRomSize)
    {
        return fail("the reference image is not a 1 MB ROM");
    }
    if (address < kMinFlashStart || static_cast<std::size_t>(address) + length > kNcRomSize)
    {
        return fail("span lies outside the calibration region");
    }

    for (std::size_t i = address; i < static_cast<std::size_t>(address) + length; ++i)
    {
        if (image[i] != 0xFF)
        {
            char byte_str[8];
            std::snprintf(byte_str, sizeof(byte_str), "0x%02X", image[i]);
            return fail("not erased: " + addr_str(static_cast<uint32_t>(i)) + " holds " + byte_str +
                        ", so this span is in use");
        }
    }

    for (const ChecksumEntry& e : checksum_entries(image))
    {
        const auto lo = static_cast<std::size_t>(e.start);
        const auto hi = static_cast<std::size_t>(e.end);
        if (address <= hi && lo < static_cast<std::size_t>(address) + length)
        {
            return fail("covered by the checksum range " + addr_str(e.start) + ".." + addr_str(e.end));
        }
    }
    return t;
}

ProbeTarget find_probe_target(const std::vector<uint8_t>& image, uint32_t length)
{
    ProbeTarget best;
    best.reason = "no erased, unchecksummed span found";
    if (image.size() != kNcRomSize)
    {
        best.reason = "the reference image is not a 1 MB ROM";
        return best;
    }

    std::size_t i = kMinFlashStart;
    while (i < kNcRomSize)
    {
        if (image[i] != 0xFF)
        {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < kNcRomSize && image[j] == 0xFF)
        {
            ++j;
        }

        const auto lo = static_cast<uint32_t>((i + kFlashUnit - 1) & ~(kFlashUnit - 1));
        const auto hi = static_cast<uint32_t>(j & ~(kFlashUnit - 1));
        if (hi > lo)
        {
            const uint32_t want = length ? length : (hi - lo);
            if (hi - lo >= want)
            {
                ProbeTarget t = check_probe_target(image, lo, want);
                if (t.safe() && t.length > best.length)
                {
                    best = t;
                }
            }
        }
        i = j;
    }
    return best;
}

std::vector<uint8_t> probe_pattern(uint32_t length)
{
    std::vector<uint8_t> out(length);
    for (std::size_t i = 0; i < out.size(); ++i)
    {
        out[i] = static_cast<uint8_t>((i * 7 + 0x5A) & 0xFF);
    }
    return out;
}

ProbeVerdict verify_probe(const std::vector<uint8_t>& readback, uint32_t address, uint32_t length)
{
    ProbeVerdict v;
    char buf[192];
    if (readback.size() != kNcRomSize)
    {
        std::snprintf(buf, sizeof(buf), "the read-back is %zu bytes, expected %zu (a 1 MB NC ROM)", readback.size(),
                      static_cast<std::size_t>(kNcRomSize));
        v.summary = buf;
        return v;
    }
    if (length == 0 || static_cast<std::size_t>(address) + length > readback.size())
    {
        v.summary = "the span to verify lies outside the image";
        return v;
    }
    const std::vector<uint8_t> want = probe_pattern(length);
    v.checked = length;

    v.still_erased = std::all_of(readback.begin() + address, readback.begin() + address + length,
                                 [](uint8_t b) { return b == 0xFF; });

    for (uint32_t i = 0; i < length; ++i)
    {
        const uint8_t got = readback[address + i];
        if (got != want[i])
        {
            v.first_mismatch = address + i;
            v.expected = want[i];
            v.got = got;
            if (v.still_erased)
            {
                std::snprintf(buf, sizeof(buf),
                              "NOT WRITTEN: 0x%05X..0x%05X is still erased (0xFF) — the probe never reached the flash",
                              address, address + length - 1);
            }
            else
            {
                std::snprintf(buf, sizeof(buf), "MISMATCH at 0x%05X: expected 0x%02X, read 0x%02X (%u bytes checked)",
                              v.first_mismatch, v.expected, v.got, length);
            }
            v.summary = buf;
            return v;
        }
    }
    v.ok = true;
    std::snprintf(buf, sizeof(buf), "VERIFIED: 0x%05X..0x%05X holds the probe pattern exactly (%u bytes)", address,
                  address + length - 1, length);
    v.summary = buf;
    return v;
}

namespace
{

std::size_t find_sbl_params(const std::vector<uint8_t>& sbl)
{
    static constexpr uint8_t kMagic[4] = {0x4E, 0x43, 0x53, 0x42};
    if (sbl.size() < sizeof(kMagic) + 8)
    {
        return std::string::npos;
    }
    for (std::size_t i = 0; i + sizeof(kMagic) + 8 <= sbl.size(); i += 4)
    {
        if (std::equal(std::begin(kMagic), std::end(kMagic), sbl.begin() + static_cast<std::ptrdiff_t>(i)))
        {
            return i;
        }
    }
    return std::string::npos;
}

} // namespace

bool sbl_speaks_seq(const std::vector<uint8_t>& sbl)
{
    const std::size_t at = find_sbl_params(sbl);
    if (at == std::string::npos || at + 16 > sbl.size())
    {
        return false;
    }

    static constexpr uint8_t kSeq[4] = {0x53, 0x45, 0x51, 0x32};
    return std::equal(std::begin(kSeq), std::end(kSeq), sbl.begin() + static_cast<std::ptrdiff_t>(at + 12));
}

int sbl_mode(const std::vector<uint8_t>& sbl)
{
    static constexpr std::size_t kMagicLen = 4;
    const std::size_t i = find_sbl_params(sbl);
    if (i == std::string::npos || i + kMagicLen + 8 > sbl.size())
    {
        return -1;
    }
    const std::size_t at = i + kMagicLen + 4;
    return static_cast<int>((uint32_t(sbl[at]) << 24) | (uint32_t(sbl[at + 1]) << 16) | (uint32_t(sbl[at + 2]) << 8) |
                            sbl[at + 3]);
}

bool sbl_mode_touches_flash(const std::vector<uint8_t>& sbl)
{
    const int mode = sbl_mode(sbl);
    // Anything we do not recognise is treated as dangerous.
    return mode != 3 && mode != 4;
}

bool patch_sbl_start(std::vector<uint8_t>& sbl, uint32_t start, uint32_t mode)
{
    static constexpr std::size_t kMagicLen = 4;
    const std::size_t i = find_sbl_params(sbl);
    if (i != std::string::npos)
    {
        const auto put = [&](std::size_t at, uint32_t v)
        {
            sbl[at + 0] = static_cast<uint8_t>(v >> 24);
            sbl[at + 1] = static_cast<uint8_t>(v >> 16);
            sbl[at + 2] = static_cast<uint8_t>(v >> 8);
            sbl[at + 3] = static_cast<uint8_t>(v);
        };
        put(i + kMagicLen, start);
        put(i + kMagicLen + 4, mode);
        return true;
    }
    return false;
}

namespace
{

std::string hex(uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%X", v);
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

constexpr uint8_t kNrcBadBlockSum = 0x74;

std::string uds_response_text(uint8_t svc, const std::vector<uint8_t>& resp)
{
    char buf[64];
    if (resp.empty())
    {
        return "empty diagnostic response";
    }
    if (resp[0] == 0x7F)
    {
        if (resp.size() < 3)
        {
            return "malformed negative response";
        }
        std::snprintf(buf, sizeof(buf), "NRC 0x%02X (%s) on service 0x%02X", resp[2], cansdk::nrc_to_string(resp[2]),
                      svc);
        std::string msg = buf;
        if (resp.size() > 3)
        {
            msg += " [data:";
            for (std::size_t i = 3; i < resp.size(); ++i)
            {
                std::snprintf(buf, sizeof(buf), " %02X", resp[i]);
                msg += buf;
            }
            msg += "]";
        }
        return msg;
    }
    std::snprintf(buf, sizeof(buf), "unexpected response SID 0x%02X for service 0x%02X", resp[0], svc);
    return buf;
}

constexpr std::size_t kSblMarkerSrc = 0x1F68;
constexpr std::size_t kSblMarkerOff = 0x1540;
constexpr std::size_t kLoaderBlockSize = 0x400;

void place_boot_block_marker(std::vector<uint8_t>& blob, const uint8_t* marker8)
{
    if (blob.size() < kSblMarkerOff + 12)
    {
        return;
    }
    static const uint8_t kPrefix[4] = {'0', '2', '0', '0'};
    std::copy(kPrefix, kPrefix + 4, blob.begin() + static_cast<std::ptrdiff_t>(kSblMarkerOff));
    std::copy(marker8, marker8 + 8, blob.begin() + static_cast<std::ptrdiff_t>(kSblMarkerOff + 4));
}

constexpr uint32_t kProgramTimeoutMs = 60000;

constexpr uint32_t kFlashCounterBegin = 0xFFB00;
constexpr uint32_t kFlashCounterEnd = 0xFFB80;

} // namespace

const char* stage_name(WriteStage s)
{
    switch (s)
    {
    case WriteStage::Idle:
        return "idle";
    case WriteStage::Session:
        return "opening a programming session";
    case WriteStage::FlashCounter:
        return "reading the flash counter";
    case WriteStage::Prepare:
        return "requesting download";
    case WriteStage::BootBlock:
        return "uploading the loader";
    case WriteStage::Erase:
        return "ERASING FLASH — DO NOT INTERRUP";
    case WriteStage::Program:
        return "writing flash";
    case WriteStage::Finalise:
        return "finalising";
    case WriteStage::Verify:
        return "verifying";
    case WriteStage::Done:
        return "done";
    }
    return "?";
}

bool stage_is_destructive(WriteStage s)
{
    return s == WriteStage::Erase || s == WriteStage::Program || s == WriteStage::Finalise || s == WriteStage::Verify;
}

Mx5Writer::Mx5Writer(IChannel& channel, cansdk::IsoTpConfig cfg) : channel_(channel), cfg_(cfg)
{
}

Result<uint32_t> Mx5Writer::read_flash_counter()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);

    auto r = uds.request(0xB1, {0x00, 0xB2, 0x00});
    if (!r)
    {
        return Result<uint32_t>::error("flash counter B1 00 B2 00: " + r.error());
    }

    uint32_t value = 0;
    std::size_t from = r->size() > 2 ? 2 : 0;
    for (std::size_t i = from; i < r->size() && i < from + 4; ++i)
    {
        value = (value << 8) | (*r)[i];
    }
    return value;
}

Result<void> Mx5Writer::request_download()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);

    if (auto r = uds.request(0x34, {0x00, 0x00, 0x80, 0x00, 0x00, 0x0F, 0xF8, 0x00}); !r)
    {
        return Result<void>::error("requestDownload 34: " + r.error());
    }
    return {};
}

void Mx5Writer::begin_events()
{
    resent_blocks_ = 0;
    notes_.clear();
}

void Mx5Writer::finish_report(WriteReport& report) const
{
    report.resent_blocks = resent_blocks_;
    report.notes = notes_;
}

Result<void> Mx5Writer::transfer(const uint8_t* data, std::size_t size, WriteStage stage, std::size_t progress_base,
                                 std::size_t progress_total, const Progress& progress, bool sequenced)
{
    if (block_size_ == 0)
    {
        return Result<void>::error("transfer block size must be non-zero");
    }

    cansdk::IsoTpConfig cfg = cfg_;
    cfg.total_timeout_ms = kProgramTimeoutMs;
    cfg.p2_timeout_ms = kProgramTimeoutMs;

    constexpr int kMaxSendsPerBlock = 4;
    uint8_t bsc = 0;
    for (std::size_t at = 0; at < size; at += block_size_)
    {
        const std::size_t n = size - at < block_size_ ? size - at : block_size_;
        bsc = static_cast<uint8_t>(bsc + 1);
        const uint32_t sum = sequenced ? block_sum(data + at, n) : 0;
        const std::string where = "transferData 36 at +" + hex(static_cast<uint32_t>(at)) + ": ";

        std::vector<uint8_t> pdu;
        pdu.reserve(1 + 5 + n);
        pdu.push_back(0x36);
        if (sequenced)
        {
            pdu.push_back(bsc);
            pdu.push_back(static_cast<uint8_t>(sum >> 24));
            pdu.push_back(static_cast<uint8_t>(sum >> 16));
            pdu.push_back(static_cast<uint8_t>(sum >> 8));
            pdu.push_back(static_cast<uint8_t>(sum));
        }
        pdu.insert(pdu.end(), data + at, data + at + n);

        for (int attempt = 1;; ++attempt)
        {
            cansdk::IsoTpTransport tp(channel_, cfg);
            if (!sequenced)
            {
                cansdk::UdsClient uds(tp);
                const std::vector<uint8_t> params(pdu.begin() + 1, pdu.end());
                if (auto r = uds.request(0x36, params); !r)
                {
                    return Result<void>::error(where + r.error());
                }
                break;
            }

            if (auto s = tp.send(pdu); !s)
            {
                return Result<void>::error(where + s.error());
            }
            std::vector<uint8_t> resp;
            const int max_pending = cfg.max_response_pending > 0 ? cfg.max_response_pending : 8;
            for (int pending = 0;; ++pending)
            {
                auto r = tp.recv(cfg.total_timeout_ms);
                if (!r)
                {
                    return Result<void>::error(where + r.error());
                }
                resp = *r;
                const bool busy = resp.size() >= 3 && resp[0] == 0x7F && resp[2] == 0x78;
                if (!busy || pending >= max_pending)
                {
                    break;
                }
            }

            std::string saw;
            if (resp.size() == 2 && resp[0] == 0x76)
            {
                const uint8_t echoed = resp[1];
                if (echoed == bsc)
                {
                    break;
                }
                if (echoed != static_cast<uint8_t>(bsc - 1))
                {
                    return Result<void>::error(where + "loader echoed block sequence counter " + hex(echoed) +
                                               ", sent " + hex(bsc) + " — the stream is out of step, aborting");
                }
                saw = "the loader received the PREVIOUS block again (echoed " + hex(echoed) + ")";
            }
            else if (resp.size() == 7 && resp[0] == 0x7F && resp[1] == 0x36 && resp[2] == kNrcBadBlockSum)
            {
                const uint32_t seen =
                    (uint32_t(resp[3]) << 24) | (uint32_t(resp[4]) << 16) | (uint32_t(resp[5]) << 8) | resp[6];
                char buf[112];
                std::snprintf(buf, sizeof(buf),
                              "the loader received data that does not add up to this block (sum %08X, sent %08X)", seen,
                              sum);
                saw = buf;
                if (at >= block_size_ && seen == block_sum(data + at - block_size_, block_size_))
                {
                    saw += " — it is the PREVIOUS block's data under this block's counter";
                }
            }
            else
            {
                return Result<void>::error(where + uds_response_text(0x36, resp));
            }

            const bool give_up = attempt >= kMaxSendsPerBlock;
            char note[256];
            std::snprintf(note, sizeof(note), "block at +0x%X (bsc 0x%02X): %s and programmed nothing — %s",
                          static_cast<unsigned>(at), bsc, saw.c_str(), give_up ? "giving up" : "re-sending");
            notes_.emplace_back(note);
            if (give_up)
            {
                return Result<void>::error(where + "the loader keeps receiving a stale block (" +
                                           std::to_string(attempt) + " sends) — the adapter is replaying, aborting");
            }
            ++resent_blocks_;
        }

        if (progress && !progress({stage, progress_base + at + n, progress_total}))
        {
            return Result<void>::error("cancelled");
        }
    }
    return {};
}

Result<void> Mx5Writer::transfer_exit()
{
    cansdk::IsoTpConfig cfg = cfg_;
    cfg.total_timeout_ms = kProgramTimeoutMs;
    cfg.p2_timeout_ms = kProgramTimeoutMs;

    cansdk::IsoTpTransport tp(channel_, cfg);
    cansdk::UdsClient uds(tp);
    if (auto r = uds.request(0x37, {}); !r)
    {
        return Result<void>::error("requestTransferExit 37: " + r.error());
    }
    return {};
}

Result<void> Mx5Writer::upload_loader(const std::vector<uint8_t>& sbl, const Progress& progress)
{
    if (sbl.empty())
    {
        return Result<void>::error("no SBL supplied");
    }
    if (sbl.size() > kBootBlockSize)
    {
        return Result<void>::error("SBL is " + std::to_string(sbl.size()) +
                                   " bytes, larger than the 0x1800 boot block");
    }
    // Guard on what the loader will DO, not on which blob it is: a loader
    // patched to write, probe or erase starts erasing on its final upload
    // frame, and this path has no business running one. Post-mortem and read
    // never raise FWE, so they are welcome here.
    if (sbl_mode_touches_flash(sbl))
    {
        return Result<void>::error("upload_loader() will not run a loader in a flash-touching mode (mode " +
                                   std::to_string(sbl_mode(sbl)) + "); use write_via_sbl() instead");
    }
    if (block_size_ != kLoaderBlockSize)
    {
        return Result<void>::error("loader transfers require 0x400-byte blocks");
    }

    std::vector<uint8_t> blob = sbl;
    blob.resize(kBootBlockSize, 0xFF);

    static const uint8_t kNc1Marker[8] = {'*', 'S', 'B', 'L', '_', 'E', 'N', 'D'};
    place_boot_block_marker(blob, kNc1Marker);

    if (auto r = bring_up(); !r)
    {
        return r;
    }

    (void)read_flash_counter();
    if (auto r = request_download(); !r)
    {
        return r;
    }

    return transfer(blob.data(), blob.size(), WriteStage::BootBlock, 0, blob.size(), progress);
}

Result<void> Mx5Writer::bring_up()
{
    Mx5Flash flash(channel_, cfg_);
    flash.set_salts(salts_);
    if (auto r = flash.tester_present(); !r)
    {
        return r;
    }
    if (auto r = flash.enter_session(); !r)
    {
        return r;
    }
    if (auto r = flash.unlock(); !r)
    {
        return r;
    }
    unlocked_salt_ = flash.unlocked_salt();
    return {};
}

WriteReport Mx5Writer::write(const std::vector<uint8_t>& image, const FlashPlan& plan, Progress progress, bool verify)
{
    WriteReport report;
    report.start = plan.start;
    report.length = plan.length();

    const auto fail = [&](WriteStage stage, const std::string& why)
    {
        report.ok = false;
        report.reached = stage;
        report.error = why;
        report.ecu_may_be_partial = stage_is_destructive(stage);
        return report;
    };

    if (!plan.ok())
    {
        return fail(WriteStage::Idle, plan.reason);
    }
    if (image.size() != kNcRomSize)
    {
        return fail(WriteStage::Idle,
                    "image is " + std::to_string(image.size()) + " bytes, expected " + std::to_string(kNcRomSize));
    }
    if (block_size_ != kLoaderBlockSize)
    {
        return fail(WriteStage::Idle, "loader transfers require 0x400-byte blocks");
    }
    if (plan.start < kMinFlashStart || plan.end > image.size() || plan.start >= plan.end)
    {
        return fail(WriteStage::Idle, "the plan does not describe a writable span");
    }

    if (!checksums_valid(image))
    {
        return fail(WriteStage::Idle, "the image has invalid internal checksums — correct them before writing");
    }

    const std::size_t total = kBootBlockSize + plan.length();
    const auto tick = [&](WriteStage stage, std::size_t done) { return !progress || progress({stage, done, total}); };

    report.reached = WriteStage::Session;
    if (!tick(WriteStage::Session, 0))
    {
        return fail(WriteStage::Session, "cancelled");
    }
    if (auto r = bring_up(); !r)
    {
        return fail(WriteStage::Session, r.error());
    }

    report.reached = WriteStage::FlashCounter;
    if (auto c = read_flash_counter(); c)
    {
        report.flash_counter = *c;
    }

    report.reached = WriteStage::Prepare;
    if (!tick(WriteStage::Prepare, 0))
    {
        return fail(WriteStage::Prepare, "cancelled");
    }
    if (auto r = request_download(); !r)
    {
        return fail(WriteStage::Prepare, r.error());
    }

    report.reached = WriteStage::BootBlock;
    const std::size_t upload_head = kBootBlockSize - block_size_;
    if (auto r = transfer(image.data(), upload_head, WriteStage::BootBlock, 0, total, progress); !r)
    {
        return fail(WriteStage::BootBlock, r.error());
    }

    if (!tick(WriteStage::Erase, upload_head))
    {
        return fail(WriteStage::BootBlock, "cancelled before erase");
    }
    report.reached = WriteStage::Erase;
    if (auto r = transfer(image.data() + upload_head, block_size_, WriteStage::Erase, upload_head, total, progress); !r)
    {
        return fail(WriteStage::Erase, r.error());
    }

    report.reached = WriteStage::Program;
    if (auto r =
            transfer(image.data() + plan.start, plan.length(), WriteStage::Program, kBootBlockSize, total, progress);
        !r)
    {
        return fail(WriteStage::Program, r.error());
    }

    report.reached = WriteStage::Finalise;
    if (auto r = transfer_exit(); !r)
    {
        return fail(WriteStage::Finalise, r.error());
    }

    if (verify)
    {
        report.reached = WriteStage::Verify;
        Mx5Flash flash(channel_, cfg_);
        flash.set_salts(salts_);
        if (auto r = flash.tester_present(); !r)
        {
            return fail(WriteStage::Verify, "the ECU stopped answering after the write: " + r.error());
        }
        if (auto r = flash.enter_session(); !r)
        {
            return fail(WriteStage::Verify, r.error());
        }
        if (auto r = flash.unlock(); !r)
        {
            return fail(WriteStage::Verify, r.error());
        }
        constexpr uint16_t kReadBlock = 0x400;
        for (uint32_t at = plan.start; at < plan.end; at += kReadBlock)
        {
            const uint16_t n = static_cast<uint16_t>(plan.end - at < kReadBlock ? plan.end - at : kReadBlock);
            auto got = flash.read_block(at, n);
            if (!got)
            {
                return fail(WriteStage::Verify, "read-back failed at " + hex(at) + ": " + got.error());
            }
            for (uint16_t i = 0; i < n; ++i)
            {
                const uint32_t addr = at + i;

                if (addr >= kFlashCounterBegin && addr < kFlashCounterEnd)
                {
                    continue;
                }
                if ((*got)[i] != image[addr])
                {
                    return fail(WriteStage::Verify, "the ECU does not hold what we wrote: first mismatch at " +
                                                        hex(addr) + ". Reflash before starting the engine.");
                }
            }
            report.verified_bytes += n;
            if (!tick(WriteStage::Verify, total))
            {

                return fail(WriteStage::Verify, "verification cancelled before it finished");
            }
        }
    }

    report.ok = true;
    report.reached = WriteStage::Done;
    report.ecu_may_be_partial = false;
    (void)tick(WriteStage::Done, total);
    return report;
}

WriteReport Mx5Writer::write_via_sbl(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                     Progress progress, uint32_t start)
{
    WriteReport report;

    report.start = start;
    report.length = kNcRomSize - start;
    begin_events();

    const auto fail = [&](WriteStage stage, const std::string& why, bool destructive)
    {
        report.ok = false;
        report.reached = stage;
        report.error = why;
        report.ecu_may_be_partial = destructive;
        finish_report(report);
        return report;
    };

    if (sbl.empty())
    {
        return fail(WriteStage::Idle, "no write-SBL supplied (assets/mx5/nc_sbl.bin missing at build)", false);
    }
    if (block_size_ != kLoaderBlockSize)
    {
        return fail(WriteStage::Idle, "loader transfers require 0x400-byte blocks", false);
    }
    if (sbl.size() > kBootBlockSize)
    {
        return fail(WriteStage::Idle,
                    "write-SBL is " + std::to_string(sbl.size()) + " bytes, larger than the 0x1800 boot block", false);
    }
    if (image.size() != kNcRomSize)
    {
        return fail(WriteStage::Idle,
                    "image is " + std::to_string(image.size()) + " bytes, expected " + std::to_string(kNcRomSize),
                    false);
    }
    if (!checksums_valid(image))
    {
        return fail(WriteStage::Idle, "the image has invalid internal checksums — correct them before writing", false);
    }

    if (sbl == embedded_sbl())
    {
        const NcGeneration gen = nc_generation(image);
        if (gen != NcGeneration::NC1)
        {
            return fail(WriteStage::Idle,
                        std::string("this image is ") + nc_generation_name(gen) +
                            " (generation byte 0x2030), and the built-in write-SBL has only been validated on NC1. "
                            "Use a loader validated for this generation through the library API, or flash with the "
                            "vendor tool.",
                        false);
        }
    }

    cfg_.max_response_pending = 32;

    std::vector<uint8_t> blob = sbl;
    blob.resize(kBootBlockSize, 0xFF);
    place_boot_block_marker(blob, image.data() + kSblMarkerSrc);

    if (start != kMinFlashStart)
    {
        const auto& bases = sbl_erase_bases();
        if (std::find(bases.begin(), bases.end(), start) == bases.end())
        {
            return fail(WriteStage::Idle,
                        "start " + hex(start) + " is not an erase-block base; a differential flash must begin on one",
                        false);
        }
        if (!patch_sbl_start(blob, start))
        {
            return fail(WriteStage::Idle,
                        "this loader carries no differential-flash parameter, so it can only flash from " +
                            hex(kMinFlashStart) + " — supply the loader, or write the full region",
                        false);
        }
    }
    else
    {

        (void)patch_sbl_start(blob, kMinFlashStart);
    }

    const std::size_t total = kBootBlockSize + report.length;
    const auto tick = [&](WriteStage stage, std::size_t done) { return !progress || progress({stage, done, total}); };

    report.reached = WriteStage::Session;
    if (!tick(WriteStage::Session, 0))
    {
        return fail(WriteStage::Session, "cancelled", false);
    }
    if (auto r = bring_up(); !r)
    {
        return fail(WriteStage::Session, r.error(), false);
    }

    report.reached = WriteStage::FlashCounter;
    if (auto c = read_flash_counter(); c)
    {
        report.flash_counter = *c;
    }

    report.reached = WriteStage::Prepare;
    if (!tick(WriteStage::Prepare, 0))
    {
        return fail(WriteStage::Prepare, "cancelled", false);
    }
    if (auto r = request_download(); !r)
    {
        return fail(WriteStage::Prepare, r.error(), false);
    }

    report.reached = WriteStage::BootBlock;
    const std::size_t upload_head = kBootBlockSize - block_size_;
    if (auto r = transfer(blob.data(), upload_head, WriteStage::BootBlock, 0, total, progress); !r)
    {
        return fail(WriteStage::BootBlock, r.error(), false);
    }

    if (!tick(WriteStage::Erase, upload_head))
    {
        return fail(WriteStage::BootBlock, "cancelled before erase", false);
    }
    report.reached = WriteStage::Erase;
    if (auto r = transfer(blob.data() + upload_head, block_size_, WriteStage::Erase, upload_head, total, progress); !r)
    {
        return fail(WriteStage::Erase, r.error(), true);
    }

    report.reached = WriteStage::Program;
    if (auto r = transfer(image.data() + start, report.length, WriteStage::Program, kBootBlockSize, total, progress,
                          sbl_speaks_seq(blob));
        !r)
    {
        return fail(WriteStage::Program, r.error(), true);
    }

    report.reached = WriteStage::Finalise;
    if (auto r = transfer_exit(); !r)
    {
        return fail(WriteStage::Finalise, r.error(), true);
    }

    report.ok = true;
    report.reached = WriteStage::Done;
    report.ecu_may_be_partial = false;
    report.needs_power_cycle = true;
    report.verified_bytes = 0;
    finish_report(report);
    (void)tick(WriteStage::Done, total);
    return report;
}

WriteReport Mx5Writer::probe_program(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                     uint32_t address, const std::vector<uint8_t>& data, Progress progress)
{
    WriteReport report;
    report.start = address;
    report.length = data.size();
    begin_events();

    const auto fail = [&](WriteStage stage, const std::string& why, bool destructive)
    {
        report.ok = false;
        report.reached = stage;
        report.error = why;
        report.ecu_may_be_partial = destructive;
        finish_report(report);
        return report;
    };

    if (sbl.empty())
    {
        return fail(WriteStage::Idle, "no write-SBL supplied", false);
    }
    if (block_size_ != kLoaderBlockSize)
    {
        return fail(WriteStage::Idle, "loader transfers require 0x400-byte blocks", false);
    }
    const ProbeTarget target = check_probe_target(image, address, static_cast<uint32_t>(data.size()));
    if (!target.safe())
    {
        return fail(WriteStage::Idle, "unsafe probe target: " + target.reason, false);
    }
    if (sbl == embedded_sbl() && nc_generation(image) != NcGeneration::NC1)
    {
        return fail(WriteStage::Idle,
                    std::string("this image is ") + nc_generation_name(nc_generation(image)) +
                        ", and the built-in loader is validated on NC1 only",
                    false);
    }

    std::vector<uint8_t> blob = sbl;
    blob.resize(kBootBlockSize, 0xFF);
    place_boot_block_marker(blob, image.data() + kSblMarkerSrc);
    if (!patch_sbl_start(blob, address, 1))
    {
        return fail(WriteStage::Idle,
                    "this loader has no mode parameter, so it cannot program without erasing — probing needs ours",
                    false);
    }

    cfg_.max_response_pending = 32;
    const std::size_t total = kBootBlockSize + data.size();
    const auto tick = [&](WriteStage stage, std::size_t done) { return !progress || progress({stage, done, total}); };

    report.reached = WriteStage::Session;
    if (!tick(WriteStage::Session, 0))
    {
        return fail(WriteStage::Session, "cancelled", false);
    }
    if (auto r = bring_up(); !r)
    {
        return fail(WriteStage::Session, r.error(), false);
    }
    report.reached = WriteStage::FlashCounter;
    if (auto c = read_flash_counter(); c)
    {
        report.flash_counter = *c;
    }
    report.reached = WriteStage::Prepare;
    if (auto r = request_download(); !r)
    {
        return fail(WriteStage::Prepare, r.error(), false);
    }

    report.reached = WriteStage::BootBlock;
    if (auto r = transfer(blob.data(), kBootBlockSize, WriteStage::BootBlock, 0, total, progress); !r)
    {
        return fail(WriteStage::BootBlock, r.error(), false);
    }

    report.reached = WriteStage::Program;
    if (auto r = transfer(data.data(), data.size(), WriteStage::Program, kBootBlockSize, total, progress,
                          sbl_speaks_seq(blob));
        !r)
    {

        return fail(WriteStage::Program, r.error(), false);
    }

    report.reached = WriteStage::Finalise;
    if (auto r = transfer_exit(); !r)
    {
        return fail(WriteStage::Finalise, r.error(), false);
    }

    report.ok = true;
    report.reached = WriteStage::Done;
    report.ecu_may_be_partial = false;
    report.needs_power_cycle = true;
    report.verified_bytes = 0;
    finish_report(report);
    (void)tick(WriteStage::Done, total);
    return report;
}

WriteReport Mx5Writer::erase_block(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl, uint32_t block,
                                   Progress progress)
{
    WriteReport report;
    report.start = block;
    report.length = 0;

    const auto fail = [&](WriteStage stage, const std::string& why, bool destructive)
    {
        report.ok = false;
        report.reached = stage;
        report.error = why;
        report.ecu_may_be_partial = destructive;
        return report;
    };

    if (sbl.empty())
    {
        return fail(WriteStage::Idle, "no write-SBL supplied", false);
    }
    if (block_size_ != kLoaderBlockSize)
    {
        return fail(WriteStage::Idle, "loader transfers require 0x400-byte blocks", false);
    }
    if (sbl.size() > kBootBlockSize)
    {
        return fail(WriteStage::Idle,
                    "write-SBL is " + std::to_string(sbl.size()) + " bytes, larger than the 0x1800 boot block", false);
    }
    if (image.size() != kNcRomSize)
    {
        return fail(WriteStage::Idle,
                    "image is " + std::to_string(image.size()) + " bytes, expected " + std::to_string(kNcRomSize),
                    false);
    }
    const auto& bases = sbl_erase_bases();
    if (std::find(bases.begin(), bases.end(), block) == bases.end())
    {
        return fail(WriteStage::Idle, "erase target " + hex(block) + " is not an erase-block base", false);
    }
    if (block != bases.back())
    {
        return fail(WriteStage::Idle,
                    "erase target " + hex(block) + " is not the TOP block (" + hex(bases.back()) +
                        "); the loader erases every base at or above it, so only the top erases one",
                    false);
    }
    if (sbl == embedded_sbl() && nc_generation(image) != NcGeneration::NC1)
    {
        return fail(WriteStage::Idle,
                    std::string("this image is ") + nc_generation_name(nc_generation(image)) +
                        ", and the built-in loader is validated on NC1 only",
                    false);
    }

    std::vector<uint8_t> blob = sbl;
    blob.resize(kBootBlockSize, 0xFF);
    place_boot_block_marker(blob, image.data() + kSblMarkerSrc);
    if (!patch_sbl_start(blob, block, 2))
    {
        return fail(WriteStage::Idle, "this loader has no mode parameter, so it cannot erase-only — needs ours", false);
    }

    cfg_.max_response_pending = 32;
    const std::size_t total = kBootBlockSize;
    const auto tick = [&](WriteStage stage, std::size_t done) { return !progress || progress({stage, done, total}); };

    report.reached = WriteStage::Session;
    if (auto r = bring_up(); !r)
    {
        return fail(WriteStage::Session, r.error(), false);
    }
    report.reached = WriteStage::FlashCounter;
    if (auto c = read_flash_counter(); c)
    {
        report.flash_counter = *c;
    }
    report.reached = WriteStage::Prepare;
    if (auto r = request_download(); !r)
    {
        return fail(WriteStage::Prepare, r.error(), false);
    }

    report.reached = WriteStage::BootBlock;
    const std::size_t upload_head = kBootBlockSize - block_size_;
    if (auto r = transfer(blob.data(), upload_head, WriteStage::BootBlock, 0, total, progress); !r)
    {
        return fail(WriteStage::BootBlock, r.error(), false);
    }

    if (!tick(WriteStage::Erase, upload_head))
    {
        return fail(WriteStage::BootBlock, "cancelled before erase", false);
    }
    report.reached = WriteStage::Erase;
    if (auto r = transfer(blob.data() + upload_head, block_size_, WriteStage::Erase, upload_head, total, progress); !r)
    {
        return fail(WriteStage::Erase, r.error(), true);
    }

    report.reached = WriteStage::Finalise;
    if (auto r = transfer_exit(); !r)
    {
        return fail(WriteStage::Finalise, r.error(), true);
    }

    report.ok = true;
    report.reached = WriteStage::Done;
    report.ecu_may_be_partial = false;
    report.needs_power_cycle = true;
    (void)tick(WriteStage::Done, total);
    return report;
}

PostMortem Mx5Writer::post_mortem(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl)
{
    PostMortem pm;
    const auto fail = [&](EcuState state, std::string why)
    {
        pm.state = state;
        pm.ok = false;
        pm.error = std::move(why);
        return pm;
    };
    if (sbl.empty())
    {
        return fail(EcuState::Unknown, "no write-SBL supplied");
    }
    if (image.size() < kSblMarkerSrc + 8)
    {
        return fail(EcuState::Unknown, "the image is too short to supply the boot-block marker");
    }
    if (block_size_ != kLoaderBlockSize)
    {
        return fail(EcuState::Unknown, "loader transfers require 0x400-byte blocks");
    }

    const auto probe = [&](std::vector<uint8_t> req) -> std::vector<uint8_t>
    {
        cansdk::IsoTpConfig cfg = cfg_;
        cfg.p2_timeout_ms = 1000;
        cfg.total_timeout_ms = 1500;
        cansdk::IsoTpTransport tp(channel_, cfg);
        if (!tp.send(req))
        {
            return {};
        }
        for (int tries = 0; tries < 4; ++tries)
        {
            auto r = tp.recv(cfg.total_timeout_ms);
            if (!r)
            {
                return {};
            }
            const auto& b = *r;
            const bool positive = !b.empty() && b[0] == (req[0] | 0x40);
            const bool negative = b.size() >= 3 && b[0] == 0x7F && b[1] == req[0];
            if (positive || negative)
            {
                return b;
            }
        }
        return {};
    };

    const auto dump = [&](std::string& err) -> bool
    {
        cansdk::IsoTpTransport tp(channel_, cfg_);
        cansdk::UdsClient uds(tp);
        for (uint8_t idx = 0; idx < kBbWords; ++idx)
        {
            auto r = uds.request(0x22, {idx});
            if (!r)
            {
                err = "black-box word " + std::to_string(idx) + ": " + r.error();
                return false;
            }
            if (r->size() < 5 || (*r)[0] != idx)
            {
                err = "black-box word " + std::to_string(idx) + ": malformed answer";
                return false;
            }
            pm.words[idx] = (uint32_t((*r)[1]) << 24) | (uint32_t((*r)[2]) << 16) | (uint32_t((*r)[3]) << 8) | (*r)[4];
        }
        pm.have_record = pm.words[kBbMagic] == kBbMagicValue;
        return true;
    };

    {
        const std::vector<uint8_t> r = probe({0x22, static_cast<uint8_t>(kBbSource)});
        if (!r.empty() && r[0] == 0x62)
        {
            pm.state = EcuState::SblParked;
            std::string err;
            if (!dump(err))
            {
                return fail(EcuState::SblParked, err);
            }
            pm.ok = true;
            pm.error = "the loader is still resident; it is left parked (no reset was sent)";
            return pm;
        }
    }

    {
        const std::vector<uint8_t> r = probe({0x3E, 0x01});
        if (r.empty())
        {
            return fail(EcuState::Silent,
                        "nothing answers on the bus. The PCM is hung (or its watchdog reset it into a state that does "
                        "not talk), so the black box cannot be read over CAN. A power cycle clears it — if you have "
                        "a debugger/CN400, dump RAM 0xFFFF7FC0..0xFFFF7FE3 and 0xFFFF1FC0..0xFFFF1FE3 first.");
        }
        if (r[0] == 0x7F)
        {
            return fail(EcuState::SblStreaming,
                        "the loader is alive and still waiting for TransferData: it did NOT fail — the host timed "
                        "out first (an erase that ran past the 60 s budget?). Check the CAN trace for a late 76/78. "
                        "Nothing was read; the loader has no session to re-enter.");
        }
        if (r[0] != 0x7E)
        {
            return fail(EcuState::Unknown, "unexpected answer to TesterPresent: " + hex(r[0]));
        }
    }

    pm.state = EcuState::Bootloader;
    cfg_.max_response_pending = 32;
    std::vector<uint8_t> blob = sbl;
    blob.resize(kBootBlockSize, 0xFF);
    place_boot_block_marker(blob, image.data() + kSblMarkerSrc);
    if (!patch_sbl_start(blob, kMinFlashStart, kSblModePostMortem))
    {
        return fail(EcuState::Bootloader, "this loader carries no mode parameter, so it cannot serve a post-mortem");
    }
    if (auto r = bring_up(); !r)
    {
        return fail(EcuState::Bootloader, "re-entering the programming session: " + r.error());
    }

    {
        const std::vector<uint8_t> r = probe({0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04});
        if (!r.empty() && r[0] == 0x63)
        {
            pm.state = EcuState::Application;
        }
    }
    (void)read_flash_counter();
    if (auto r = request_download(); !r)
    {
        return fail(pm.state, r.error());
    }
    if (auto r = transfer(blob.data(), blob.size(), WriteStage::BootBlock, 0, blob.size(), {}); !r)
    {
        return fail(pm.state, "uploading the loader in post-mortem mode: " + r.error());
    }
    std::string err;
    if (!dump(err))
    {
        return fail(pm.state, err);
    }
    pm.ok = true;

    const char* back = pm.state == EcuState::Application ? "its firmware" : "its boot ROM";
    if (auto r = transfer_exit(); !r)
    {
        pm.error = "record read; the loader did not confirm the hand-back (" + r.error() +
                   ") — power-cycle before doing anything else";
    }
    else
    {
        pm.error = std::string("record read; the PCM was reset back into ") + back;
    }
    return pm;
}

} // namespace canmatik::mx5
