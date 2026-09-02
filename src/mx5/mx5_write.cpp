/// @file mx5_write.cpp
/// @see mx5_write.h

#include "mx5/mx5_write.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include "cansdk/uds_client.h"
#include "mx5/mx5_flash.h"
#include "mx5/mx5_rom.h" // kNcRomSize, checksums_valid

namespace canmatik::mx5
{

namespace embedded
{
// Defined by tools/embed_binary.py from assets/mx5/nc_sbl.bin at build time. The
// same symbol the (now-dormant) fast-read path references; the blob is currently
// our write-SBL (firmware/nc_sbl).
extern const unsigned char mx5_sbl[];
extern const unsigned long mx5_sbl_size;
} // namespace embedded

std::vector<uint8_t> embedded_sbl()
{
    return std::vector<uint8_t>(embedded::mx5_sbl, embedded::mx5_sbl + embedded::mx5_sbl_size);
}

const std::vector<uint32_t>& sbl_erase_bases()
{
    // Derived from the one block map we already have (sh7058_blocks(): 8 x 4 KB,
    // 1 x 96 KB, 7 x 128 KB, recovered from romdrop's snap constants) rather than
    // written out again — a second hand-kept copy of this table is exactly how the
    // 0x8000 block's real 96 KB span gets mis-remembered as 4 KB.
    //
    // It matches FLASH_ERASE_BLOCKS in firmware/nc_sbl/flash_map.c, minus the two boot
    // blocks the loader never erases. The loader validates the patched start
    // against its own copy too, so a start this side thinks legal but the loader
    // does not is refused before anything is erased.
    static const std::vector<uint32_t> kBases = [] {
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
        return kMinFlashStart; // unknown shape: rewrite everything
    }
    std::size_t first = kMinFlashStart;
    while (first < kNcRomSize && current[first] == wanted[first])
    {
        ++first;
    }
    if (first >= kNcRomSize)
    {
        return kMinFlashStart; // identical; caller decides whether to write at all
    }
    // "Round down to the containing erase block" is exactly snap_to_block(), so
    // use it rather than re-deriving the rule from the base list.
    const uint32_t start = snap_to_block(static_cast<uint32_t>(first));
    return start < kMinFlashStart ? kMinFlashStart : start;
}

ProbeTarget check_probe_target(const std::vector<uint8_t>& image, uint32_t address, uint32_t length)
{
    ProbeTarget t{address, length, {}};
    const auto fail = [&](std::string why) {
        t.reason = std::move(why);
        return t;
    };
    const auto addr_str = [](uint32_t v) {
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
    // Already erased? Programming only clears 1 -> 0, so anything else here would
    // need an erase first — which is the whole thing a probe avoids.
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
    // Covered by a checksum? Then writing it invalidates the image even though
    // nothing reads the bytes themselves.
    for (const ChecksumEntry& e : checksum_entries(image))
    {
        const auto lo = static_cast<std::size_t>(e.start);
        const auto hi = static_cast<std::size_t>(e.end); // inclusive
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
    // Walk the erased runs and keep the longest one that survives the full check.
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
        // Trim to program-unit boundaries inside the run.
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

    // All 0xFF means the programming never happened at all — a different failure
    // from "landed wrong", and the one that says the write path did nothing.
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

// The loader's parameter block is { 'NCSB', start, mode [, 'SEQ2'] }, big-endian
// words. Found by magic rather than at a fixed offset so the loader can be
// relaid out freely. Returns the offset of the magic, or npos.
std::size_t find_sbl_params(const std::vector<uint8_t>& sbl)
{
    static constexpr uint8_t kMagic[4] = {0x4E, 0x43, 0x53, 0x42}; // 'NCSB'
    if (sbl.size() < sizeof(kMagic) + 8)
    {
        return std::string::npos;
    }
    for (std::size_t i = 0; i + sizeof(kMagic) + 8 <= sbl.size(); i += 4) // word-aligned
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
    // 'SEQ2' — SBL_PROTO_SEQ in sbl.c. 'SEQ1' (counter, no checksum) was never
    // shipped: it went straight from the 2026-09-02 bench into SEQ2.
    static constexpr uint8_t kSeq[4] = {0x53, 0x45, 0x51, 0x32};
    return std::equal(std::begin(kSeq), std::end(kSeq), sbl.begin() + static_cast<std::ptrdiff_t>(at + 12));
}

bool patch_sbl_start(std::vector<uint8_t>& sbl, uint32_t start, uint32_t mode)
{
    static constexpr std::size_t kMagicLen = 4;
    const std::size_t i = find_sbl_params(sbl);
    if (i != std::string::npos)
    {
        const auto put = [&](std::size_t at, uint32_t v) {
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

/// The loader's block checksum (SBL_PROTO_SEQ in sbl.c): the plain 32-bit sum of
/// the block's big-endian words. `n` is a multiple of 4 on every path that uses it.
uint32_t block_sum(const uint8_t* p, std::size_t n)
{
    uint32_t s = 0;
    for (std::size_t i = 0; i + 4 <= n; i += 4)
    {
        s += (uint32_t(p[i]) << 24) | (uint32_t(p[i + 1]) << 16) | (uint32_t(p[i + 2]) << 8) | p[i + 3];
    }
    return s;
}

/// Our loader's "block checksum mismatch" NRC: `7F 36 74 <sum it computed>`.
constexpr uint8_t kNrcBadBlockSum = 0x74;

/// An unexpected raw answer to `svc`, worded exactly as UdsClient::request words
/// it ("NRC 0x.. (..) on service 0x.. [data: ..]"), so the loader-error decoders
/// that parse that text keep working when the transport is driven directly.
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

/// The PCM's 0x36 handler (RE'd in spec 018) scans each uploaded block for the
/// 8-byte ASCII marker the ECU keeps at ROM 0x1F68 (NC1/LFH9ED = "*SBL_END"). The
/// marker must appear in the FINAL upload block and NOWHERE earlier: a marker seen
/// while blocks remain is refused 7F 36 72 (ROM 0x1C58) exactly as a missing one
/// is (0x1C6E). So it cannot live in the loader code (an early block) — the host
/// stamps it here, into the last of the six 0x400 blocks, at romdrop's offset
/// 0x1540 with its "0200" prefix, taking the 8 marker bytes from the image so it
/// adapts by generation. `marker8` is the ECU's 0x1F68 bytes (image.data()+0x1F68).
constexpr std::size_t kSblMarkerSrc = 0x1F68; ///< where the ECU keeps the marker
constexpr std::size_t kSblMarkerOff = 0x1540; ///< where romdrop stamps it in the upload (block 6)
constexpr std::size_t kLoaderBlockSize = 0x400; ///< captured framing and SBL receive-buffer capacity

void place_boot_block_marker(std::vector<uint8_t>& blob, const uint8_t* marker8)
{
    if (blob.size() < kSblMarkerOff + 12)
    {
        return; // upload smaller than a full boot block — nothing to stamp
    }
    static const uint8_t kPrefix[4] = {'0', '2', '0', '0'};
    std::copy(kPrefix, kPrefix + 4, blob.begin() + static_cast<std::ptrdiff_t>(kSblMarkerOff));
    std::copy(marker8, marker8 + 8, blob.begin() + static_cast<std::ptrdiff_t>(kSblMarkerOff + 4));
}

/// Erasing a 128 KB slab takes the PCM far longer than a diagnostic reply, so
/// the transfer steps get their own patience. romdrop waits 5 s per read and
/// tolerates responsePending; we do both, and give the first data block extra
/// room because that is when the erase actually happens. 60 s matches the
/// reference tools' responsePending budget — a documented soft-brick was an SBL
/// going silent during erase for longer than a shorter recv timeout (GitHub #11).
constexpr uint32_t kProgramTimeoutMs = 60000;

/// The flash-counter / _WDS housekeeping region. The ECU stamps its counter in
/// the first few bytes, so read-back verification must skip it or a perfectly
/// good flash reports a false mismatch (GitHub #10).
///
/// The span is the whole 128-byte program unit, not just the counter word: the
/// reference Denso SBL skips programming this unit entirely and leaves it 0xFF
/// for the ECU to re-stamp, and our loader now matches that (GitHub #22). So
/// every byte here reads back as erased-or-ECU-written rather than as the image,
/// and verifying any of it against the image would fail a good write.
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
    /* Verify happens only after erase/program/finalise have completed. A
     * timeout, cancellation, or mismatch there means the ECU is modified but
     * not proven good, so callers must keep showing the do-not-start warning. */
    return s == WriteStage::Erase || s == WriteStage::Program || s == WriteStage::Finalise ||
           s == WriteStage::Verify;
}

Mx5Writer::Mx5Writer(IChannel& channel, cansdk::IsoTpConfig cfg) : channel_(channel), cfg_(cfg)
{
}

Result<uint32_t> Mx5Writer::read_flash_counter()
{
    cansdk::IsoTpTransport tp(channel_, cfg_);
    cansdk::UdsClient uds(tp);

    // B1 00 B2 00 — a Mazda-proprietary read, not a standard UDS service.
    auto r = uds.request(0xB1, {0x00, 0xB2, 0x00});
    if (!r)
    {
        return Result<uint32_t>::error("flash counter B1 00 B2 00: " + r.error());
    }
    // The payload after the 0xF1 echo is the counter, big-endian, however many
    // bytes the ECU chose to send. Treat anything up to 4 as a number.
    uint32_t value = 0;
    std::size_t from = r->size() > 2 ? 2 : 0; // skip the echoed local id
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

    // Replayed verbatim from romdrop (FUN_0040472f). Do not "clean this up"
    // into a computed address/length: the ECU has never been observed to accept
    // anything else, and the loader derives placement from the stream length,
    // not from these bytes.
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

    // BRICK INVARIANT (GitHub #12): on the RAW stream (boot ROM, stock Denso
    // loader) NEVER resend a 36 TransferData block. It has no sequence counter,
    // so a resend is applied twice by the loader and corrupts the write — a
    // failed block aborts the whole write, it does not retry. (Reads are
    // idempotent and may retry; writes must not.)
    //
    // The SEQUENCED stream of our loader (`36 <bsc> <sum32> <data>`) is the one
    // place a block may go again, and only when the loader says it programmed
    // nothing: it answered `76 <previous bsc>` (it saw the block it had already
    // programmed — a replay) or `7F 36 74 <sum>` (the data under this counter
    // does not add up to what we sent — a stale payload: on the 2026-09-02 bench
    // five of 1016 blocks arrived with a fresh counter over the PREVIOUS block's
    // bytes). Re-sending is then safe by construction: a block the loader HAS
    // programmed is acknowledged, not applied again. Any other answer aborts.
    constexpr int kMaxSendsPerBlock = 4;
    uint8_t bsc = 0;
    for (std::size_t at = 0; at < size; at += block_size_)
    {
        const std::size_t n = size - at < block_size_ ? size - at : block_size_;
        bsc = static_cast<uint8_t>(bsc + 1); // first block is 1; wraps 0xFF -> 0x00 (ISO 14229)
        const uint32_t sum = sequenced ? block_sum(data + at, n) : 0;
        const std::string where = "transferData 36 at +" + hex(static_cast<uint32_t>(at)) + ": ";

        // 36 [bsc sum32] + raw bytes. No address: the loader keeps a running pointer.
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

            // Sequenced: read the loader's answer raw. Its two "not programmed,
            // send it again" replies are decided here; everything else is turned
            // into the same text UdsClient would produce, so the NRC decoders
            // (mx5_postmortem.h) keep working on it.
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

            std::string saw; // non-empty: the loader programmed nothing, and says so
            if (resp.size() == 2 && resp[0] == 0x76)
            {
                const uint8_t echoed = resp[1];
                if (echoed == bsc)
                {
                    break; // programmed and read back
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
                const uint32_t seen = (uint32_t(resp[3]) << 24) | (uint32_t(resp[4]) << 16) |
                                      (uint32_t(resp[5]) << 8) | resp[6];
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
    if (sbl == embedded_sbl())
    {
        return Result<void>::error("upload_loader() cannot run the embedded write/erase SBL — it starts erasing "
                                   "on its final upload frame; use write_via_sbl() instead");
    }
    if (block_size_ != kLoaderBlockSize)
    {
        return Result<void>::error("loader transfers require 0x400-byte blocks");
    }

    // The PCM copies exactly kBootBlockSize bytes into on-chip RAM at 0xFFFF8000
    // and jumps to offset 0, so pad the loader out to that size. The entry is at
    // offset 0; the trailing padding is never executed. 0xFF, not 0x00: diffed
    // against romdrop's real Denso-loader upload (rom_full_write.log), the PCM's
    // stock block-scan handler gave an early, unstable "78" pending one chunk
    // before our real last one — a chunk that's a long run of zero padding in our
    // blob (the real Denso loader has no such run; it's dense code throughout, so
    // that ROM code path never gets exercised against it). 0xFF matches what
    // unwritten flash reads as and avoids the long zero run.
    std::vector<uint8_t> blob = sbl;
    blob.resize(kBootBlockSize, 0xFF);
    // No image here (the read path uploads a read-SBL); the NC1 boot-block marker
    // is the literal "*SBL_END" the ECU keeps at 0x1F68 (spec 018).
    static const uint8_t kNc1Marker[8] = {'*', 'S', 'B', 'L', '_', 'E', 'N', 'D'};
    place_boot_block_marker(blob, kNc1Marker);

    if (auto r = bring_up(); !r)
    {
        return r;
    }
    // The proven write sequence reads the flash counter (B1 00 B2 00) *before*
    // requestDownload, and the ECU appears to require that exchange to accept 34:
    // an SBL upload that skipped it was rejected `7F 34 10` (generalReject) on a
    // car where session + security had just succeeded. Advisory — we don't use
    // the value (romdrop treats it as advisory too); we only need the ECU to see
    // the step so its programming state machine will accept 34.
    (void)read_flash_counter();
    if (auto r = request_download(); !r)
    {
        return r;
    }
    // Boot block only. The loader begins running once the final block lands; we
    // deliberately do not continue into a calibration transfer or send 37 — what
    // the running loader does next is the caller's protocol (read, or write).
    return transfer(blob.data(), blob.size(), WriteStage::BootBlock, 0, blob.size(), progress);
}

Result<void> Mx5Writer::bring_up()
{
    Mx5Flash flash(channel_, cfg_);
    if (auto r = flash.tester_present(); !r)
    {
        return r;
    }
    if (auto r = flash.enter_session(); !r)
    {
        return r;
    }
    return flash.unlock();
}

WriteReport Mx5Writer::write(const std::vector<uint8_t>& image, const FlashPlan& plan, Progress progress, bool verify)
{
    WriteReport report;
    report.start = plan.start;
    report.length = plan.length();

    // BRICK INVARIANT (GitHub #12): a failed write returns immediately and sends
    // NOTHING more to the ECU — in particular no DiagnosticSessionControl(default)
    // / stop-session. Tearing the session down while the ECU may still be erasing
    // or programming interrupts it mid-flash and can soft-brick. The ECU is left
    // as-is; recovery is a re-flash, not a session reset.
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
    // The ECU rejects a bad checksum, but only after the flash is already
    // erased. Catching it here costs nothing and saves a wasted write cycle.
    if (!checksums_valid(image))
    {
        return fail(WriteStage::Idle, "the image has invalid internal checksums — correct them before writing");
    }

    // Progress is measured in bytes actually pushed at the ECU: the boot block
    // plus the program, because from the operator's point of view both are the
    // wait.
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
    // A PCM that will not report its counter is not a reason to refuse a write;
    // romdrop treats the step as advisory and so do we.

    report.reached = WriteStage::Prepare;
    if (!tick(WriteStage::Prepare, 0))
    {
        return fail(WriteStage::Prepare, "cancelled");
    }
    if (auto r = request_download(); !r)
    {
        return fail(WriteStage::Prepare, r.error());
    }

    // The loader: image[0x0000:0x1800]. Sent from the image being written, not
    // from an embedded copy, exactly as romdrop does — the region is identical
    // across NC calibrations and is never itself flashed. The final frame starts
    // that loader and can erase before replying, so it is the destructive
    // boundary even though it still carries boot-block bytes.
    report.reached = WriteStage::BootBlock;
    const std::size_t upload_head = kBootBlockSize - block_size_;
    if (auto r = transfer(image.data(), upload_head, WriteStage::BootBlock, 0, total, progress); !r)
    {
        return fail(WriteStage::BootBlock, r.error());
    }

    // Announce the destructive boundary before sending it. Returning false from
    // this tick is still safe: the final loader frame has not left the host.
    if (!tick(WriteStage::Erase, upload_head))
    {
        return fail(WriteStage::BootBlock, "cancelled before erase");
    }
    report.reached = WriteStage::Erase;
    if (auto r = transfer(image.data() + upload_head, block_size_, WriteStage::Erase, upload_head, total, progress);
        !r)
    {
        return fail(WriteStage::Erase, r.error());
    }

    // Past the final loader frame the flash may be erased. There is no going
    // back to a working ECU except by completing a write.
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
                // Skip the ECU-managed flash-counter/_WDS unit — the loader never
                // programs it, so it is not what we wrote (GitHub #10, #22).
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
                // Cancelling a verify does not undo a good write, but it does
                // mean nobody has checked it. Say so.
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
    // The SBL programs from its own pointer, which we patch to `start`, up to the
    // end of flash. Record what will actually happen.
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

    // Guards — the same refuse-loudly discipline as write(). None of these has
    // touched the ECU yet, so every failure here is non-destructive.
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
    // GENERATION GATE (GitHub #14). Our clean-room loader has only ever been
    // validated against NC1: the captured Denso NC1 blob starts executing at
    // offset 0 with no header or vector table (0xB0 is a `bra` mid-dispatcher,
    // not an alternate entry), which is the convention start.S implements. We
    // have no NC2 loader to compare against, and an SBL whose entry convention
    // is wrong runs garbage with the flash already erased — a brick, not an
    // error. So refuse rather than guess.
    //
    // Only OUR loader is gated. Library callers that explicitly provide another
    // loader are responsible for matching it to the target generation.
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

    // Our SBL answers one responsePending (7F 36 78) per erase block — 14 — before
    // the final positive on the last boot-block frame. The stock 8-cap would abort
    // a perfectly healthy write, so raise the tolerance (with margin) for this
    // writer's whole lifetime; it only affects the transports it builds.
    cfg_.max_response_pending = 32;

    // The loader is padded out to the boot block; the entry is at offset 0 and the
    // trailing padding is never executed.
    std::vector<uint8_t> blob = sbl;
    blob.resize(kBootBlockSize, 0xFF); // not 0x00 — see upload_loader()
    place_boot_block_marker(blob, image.data() + kSblMarkerSrc); // spec 018: last-block *SBL_END

    // Differential flash (GitHub #15): patch the loader's start parameter so its
    // destination pointer and our stream agree. A start it will not accept, or a
    // blob with no parameter block to patch, is refused here — before the ECU is
    // touched — because the failure mode otherwise is every byte landing at the
    // wrong address on an already-erased flash.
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
                            hex(kMinFlashStart) + " — supply our loader, or write the full region",
                        false);
        }
    }
    else
    {
        // Full flash: make sure a previously patched blob cannot carry a stale
        // start into this write. Harmless if there is no parameter block.
        (void)patch_sbl_start(blob, kMinFlashStart);
    }

    const std::size_t total = kBootBlockSize + report.length;
    const auto tick = [&](WriteStage stage, std::size_t done) { return !progress || progress({stage, done, total}); };

    // The front half touches no flash, so — unlike the stock loader, which
    // collapses it all into one BootBlock stage — each step here is its own
    // NON-destructive stage. This is the whole point of the review fix: the
    // commonest real failure, a wrong security key, must not raise the "flash may
    // be partial — do not start the engine" alarm on an ECU that was never erased.

    // 1. Session: TesterPresent / programming session / security unlock.
    report.reached = WriteStage::Session;
    if (!tick(WriteStage::Session, 0))
    {
        return fail(WriteStage::Session, "cancelled", false);
    }
    if (auto r = bring_up(); !r)
    {
        return fail(WriteStage::Session, r.error(), false);
    }

    // 2. Flash counter — advisory (romdrop treats it so), and the ECU appears to
    //    require the exchange before it will accept 34. Record it for the report.
    report.reached = WriteStage::FlashCounter;
    if (auto c = read_flash_counter(); c)
    {
        report.flash_counter = *c;
    }

    // 3. RequestDownload (34). Still nothing erased.
    report.reached = WriteStage::Prepare;
    if (!tick(WriteStage::Prepare, 0))
    {
        return fail(WriteStage::Prepare, "cancelled", false);
    }
    if (auto r = request_download(); !r)
    {
        return fail(WriteStage::Prepare, r.error(), false);
    }

    // 4a. The boot-block frames except the last: the PCM copies the loader into
    //     on-chip RAM. No erase yet, so a failure here is still recoverable.
    report.reached = WriteStage::BootBlock;
    const std::size_t upload_head = kBootBlockSize - block_size_; // all but the final frame
    if (auto r = transfer(blob.data(), upload_head, WriteStage::BootBlock, 0, total, progress); !r)
    {
        return fail(WriteStage::BootBlock, r.error(), /*destructive=*/false);
    }

    // 4b. The FINAL boot-block frame: as it lands the loader runs flash_init and
    //     erases the 14 calibration blocks (one 78 per block, then the 76 that is
    //     this frame's positive response). The erase is now underway — from here a
    //     failure may leave the flash partly written, so it is destructive.
    //     Emit the Erase tick BEFORE the request: this is both the operator's
    //     unambiguous do-not-interrupt warning and the last safe cancellation.
    if (!tick(WriteStage::Erase, upload_head))
    {
        return fail(WriteStage::BootBlock, "cancelled before erase", /*destructive=*/false);
    }
    report.reached = WriteStage::Erase;
    if (auto r = transfer(blob.data() + upload_head, block_size_, WriteStage::Erase, upload_head, total, progress); !r)
    {
        return fail(WriteStage::Erase, r.error(), /*destructive=*/true);
    }

    // 5. The calibration region: image[start : end]. The SBL holds its own
    //    destination pointer (init `start`, +0x80 per 128-byte unit), so the
    //    stream MUST begin exactly at the start the loader was patched with — a
    //    span that disagrees with it lands every byte at the wrong address. Both
    //    come from the same `start` here, which is the only thing keeping them in
    //    step. length is a whole multiple of the 0x400 block and the 0x80 program
    //    unit, so no tail padding is needed and the pointer lands on end.
    //    A loader that carries 'SEQ2' gets the sequenced stream (36 <bsc> <sum> ...),
    //    which is what makes a replayed block detectable and re-sendable.
    report.reached = WriteStage::Program;
    if (auto r = transfer(image.data() + start, report.length, WriteStage::Program, kBootBlockSize, total, progress,
                          sbl_speaks_seq(blob));
        !r)
    {
        return fail(WriteStage::Program, r.error(), /*destructive=*/true);
    }

    // 6. 37 → 77 means the SBL's pointer reached end-of-flash; 7F 37 79 means the
    //    stream did not cover the region (a short/misplaced write) — our bug, so
    //    fail loudly.
    report.reached = WriteStage::Finalise;
    if (auto r = transfer_exit(); !r)
    {
        return fail(WriteStage::Finalise, r.error(), /*destructive=*/true);
    }

    // Accepted end to end. Not verified: the SBL has halted (no read service, no
    // reset), so the bytes can only be confirmed after an ignition cycle boots the
    // new firmware and a read-back compares. Say exactly that.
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

    const auto fail = [&](WriteStage stage, const std::string& why, bool destructive) {
        report.ok = false;
        report.reached = stage;
        report.error = why;
        report.ecu_may_be_partial = destructive;
        finish_report(report);
        return report;
    };

    // Every guard here runs before the ECU is touched, and none of them can be
    // waved past: a probe is only safe because the target is erased and
    // unchecksummed, so those are the preconditions, not preferences.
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
        return fail(WriteStage::Idle, std::string("this image is ") + nc_generation_name(nc_generation(image)) +
                                          ", and the built-in loader is validated on NC1 only",
                    false);
    }

    std::vector<uint8_t> blob = sbl;
    blob.resize(kBootBlockSize, 0xFF); // not 0x00 — see upload_loader()
    place_boot_block_marker(blob, image.data() + kSblMarkerSrc); // spec 018: last-block *SBL_END
    if (!patch_sbl_start(blob, address, /*mode=*/1))
    {
        return fail(WriteStage::Idle,
                    "this loader has no mode parameter, so it cannot program without erasing — probing needs ours",
                    false);
    }

    cfg_.max_response_pending = 32;
    const std::size_t total = kBootBlockSize + data.size();
    const auto tick = [&](WriteStage stage, std::size_t done) {
        return !progress || progress({stage, done, total});
    };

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

    // Upload the loader. Unlike a real write there is no erase on the final
    // frame, so nothing here is destructive — which is the entire point.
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
        // Still not destructive: nothing was erased, and a half-programmed span of
        // previously-blank flash is read by nothing.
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
    report.needs_power_cycle = true; // the loader reboots into the bootloader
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

    const auto fail = [&](WriteStage stage, const std::string& why, bool destructive) {
        report.ok = false;
        report.reached = stage;
        report.error = why;
        report.ecu_may_be_partial = destructive;
        return report;
    };

    // Erase-only is DESTRUCTIVE: it wipes the block and leaves its checksums
    // invalid until a re-flash. The block must be a real erase base, and — because
    // the loader erases every base from `block` UP — only the top base erases in
    // isolation. Refuse anything else so a "single-block" erase cannot silently
    // wipe half the flash.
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
        return fail(WriteStage::Idle, "erase target " + hex(block) + " is not the TOP block (" + hex(bases.back()) +
                                          "); the loader erases every base at or above it, so only the top erases one",
                    false);
    }
    if (sbl == embedded_sbl() && nc_generation(image) != NcGeneration::NC1)
    {
        return fail(WriteStage::Idle, std::string("this image is ") + nc_generation_name(nc_generation(image)) +
                                          ", and the built-in loader is validated on NC1 only",
                    false);
    }

    std::vector<uint8_t> blob = sbl;
    blob.resize(kBootBlockSize, 0xFF); // not 0x00 — see upload_loader()
    place_boot_block_marker(blob, image.data() + kSblMarkerSrc);
    if (!patch_sbl_start(blob, block, /*mode=*/2)) // SBL_MODE_ERASE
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

    // Upload all but the final loader frame. These bytes only populate RAM, so a
    // failure is recoverable and must not raise the partial-flash alarm.
    report.reached = WriteStage::BootBlock;
    const std::size_t upload_head = kBootBlockSize - block_size_;
    if (auto r = transfer(blob.data(), upload_head, WriteStage::BootBlock, 0, total, progress); !r)
    {
        return fail(WriteStage::BootBlock, r.error(), /*destructive=*/false);
    }

    // The FINAL boot-block frame starts the loader. It downloads flash routines
    // and erases the requested block before acknowledging this same request, so
    // any failure from this point may mean that flash has already changed.
    // Tell the operator before it leaves; cancellation at this tick is the last
    // point at which the ECU is guaranteed unchanged.
    if (!tick(WriteStage::Erase, upload_head))
    {
        return fail(WriteStage::BootBlock, "cancelled before erase", /*destructive=*/false);
    }
    report.reached = WriteStage::Erase;
    if (auto r = transfer(blob.data() + upload_head, block_size_, WriteStage::Erase, upload_head, total, progress);
        !r)
    {
        return fail(WriteStage::Erase, r.error(), /*destructive=*/true);
    }

    // No program stream — erase-only. Straight to transfer-exit; the loader answers
    // 77 once the erase loop has run.
    report.reached = WriteStage::Finalise;
    if (auto r = transfer_exit(); !r)
    {
        return fail(WriteStage::Finalise, r.error(), /*destructive=*/true);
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
    const auto fail = [&](EcuState state, std::string why) {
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

    // One raw request, one short wait, no responsePending tolerance: we want to
    // know who is there, not to get a job done. A late answer to the request the
    // write timed out on may still be queued in the adapter, so discard replies
    // that are not to the SID we just sent.
    const auto probe = [&](std::vector<uint8_t> req) -> std::vector<uint8_t> {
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

    // Read the eleven words through whoever is serving `22 <idx>`.
    const auto dump = [&](std::string& err) -> bool {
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
            pm.words[idx] = (uint32_t((*r)[1]) << 24) | (uint32_t((*r)[2]) << 16) | (uint32_t((*r)[3]) << 8) |
                            (*r)[4];
        }
        pm.have_record = pm.words[kBbMagic] == kBbMagicValue;
        return true;
    };

    // 1. Is our loader still there, parked behind its negative response?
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

    // 2. Who answers TesterPresent? The boot ROM says 7E; our loader, if it is
    //    still in its data loop, refuses with 7F 3E 11.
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

    // 3. The boot ROM is back. Re-upload our loader in post-mortem mode: no
    //    FWE, no download, no erase — it answers the last frame at once and
    //    serves the previous run's record out of RAM.
    pm.state = EcuState::Bootloader;
    cfg_.max_response_pending = 32; // the ROM may 78 while copying the loader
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
    // Boot ROM or application firmware? Both answer 3E/10/27 alike; only the
    // application serves ReadMemoryByAddress (the boot ROM refuses 23). A
    // healthy PCM — or one whose previous run completed and rebooted into its
    // firmware — is the application; a blank/partial flash leaves the ROM.
    {
        const std::vector<uint8_t> r = probe({0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04});
        if (!r.empty() && r[0] == 0x63)
        {
            pm.state = EcuState::Application;
        }
    }
    (void)read_flash_counter(); // the ECU wants to see this before it accepts 34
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
    // 37 → 77 → watchdog reset: back into the boot ROM (where recovery expects
    // it) or, on a healthy PCM, its firmware. The record is already in hand; a
    // hiccup here is only a note.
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
