#pragma once

/// @file mx5_write.h
/// Mx5Writer — reprogram a Mazda MX-5 PCM's flash over any IChannel.
///
/// **This is the destructive half of the tool.** Reading changes nothing;
/// writing replaces the code an engine runs on. Everything here is built to be
/// interruptible, verifiable, and loud about failure.
///
/// The sequence, recovered from the romdrop decompile (function addresses kept
/// for traceability, see docs/mx5-flash-protocol.md):
///
///   1. TesterPresent        `3E 01`                          (FUN_004043c0)
///   2. Programming session  `10 85`                          (FUN_00404406)
///   3. SecurityAccess       `27 01` / `27 02 <key>`           (FUN_004044af)
///   4. Flash counter        `B1 00 B2 00`                    (FUN_0040455f)
///   5. RequestDownload      `34 00 00 80 00 00 0F F8 00`     (FUN_0040472f)
///   6. TransferData         `36` + 0x400 bytes, ×6           (FUN_004047a6)
///        — the boot block, image[0x0000:0x1800], which the PCM loads into its
///          on-chip RAM at 0xFFFF8000 and executes so it can erase the flash it
///          normally runs from.
///   7. TransferData         `36` + 0x400 bytes, ×N           (FUN_004047a6)
///        — the calibration data, image[start:end].
///   8. RequestTransferExit  `37`                             (FUN_004048b9)
///
/// Two things about this protocol drive the whole design:
///
/// - **The ECU is never told a destination address.** `34` carries fixed bytes;
///   the loader infers the start from the total it receives. So a write is
///   always "from here to the end of flash" (see mx5_plan.h), and the length
///   must be exactly right or the data lands in the wrong place.
/// - **`36` carries no block sequence counter.** A dropped block is not
///   detectable in-protocol, which is why verify-by-read-back is mandatory
///   rather than optional.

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

/// Where a write got to. Order matters: it is also the progress sequence, and
/// the failure stage decides how alarming the recovery message should be.
enum class WriteStage
{
    Idle,
    Session,      ///< 3E / 10 85 / 27 — nothing has been touched yet.
    FlashCounter, ///< B1 00 B2 00 — still harmless.
    Prepare,      ///< 34 — the ECU is now expecting a program stream.
    BootBlock,    ///< uploading the RAM loader.
    Erase,        ///< ⚠ the final loader frame is erasing flash; do not interrupt.
    Program,      ///< ⚠ erased flash is being rewritten.
    Finalise,     ///< 37.
    Verify,       ///< reading back what we wrote.
    Done,
};

[[nodiscard]] const char* stage_name(WriteStage s);

/// True once a failure means the ECU may hold a partial image. Before this,
/// a failure is a nuisance; after it, the car must not be started until a
/// successful reflash.
[[nodiscard]] bool stage_is_destructive(WriteStage s);

/// One progress tick from a write.
struct WriteProgress
{
    WriteStage stage = WriteStage::Idle;
    std::size_t done = 0;
    std::size_t total = 0;
};

/// Result of a completed (or abandoned) write attempt.
struct WriteReport
{
    bool ok = false;
    WriteStage reached = WriteStage::Idle;
    std::string error;               ///< Empty when ok.
    bool ecu_may_be_partial = false; ///< Do not start the engine.
    uint32_t flash_counter = 0;
    uint32_t start = 0;
    uint32_t length = 0;
    std::size_t verified_bytes = 0;
    /// SBL path only: the write finished (37→77) but was not read back, because
    /// the loader has no read service. Ours reboots the ECU itself after the 77
    /// (GitHub #16), but it comes back up in the bootloader, which answers NRC
    /// 0x11 to a read — so byte-level confirmation still needs an ignition cycle
    /// and a fresh read. `ok` means "the ECU accepted the whole stream", not
    /// "verified".
    bool needs_power_cycle = false;
    /// Where the CAN trace of this write was saved, when capturing. The one
    /// artifact that makes a failed write debuggable — always keep it.
    std::string capture_path;
    /// Sequenced-loader path only: how many `36` blocks had to be sent again
    /// because the loader reported it had programmed nothing — it echoed the
    /// PREVIOUS block's sequence counter (a replay) or rejected the block's
    /// checksum (a stale payload under a fresh counter). Every one is also listed
    /// in `notes`. Zero on a clean bus; any other value is worth a look at the
    /// adapter.
    std::size_t resent_blocks = 0;
    /// Human-readable events the caller should log (one per resend, etc.).
    std::vector<std::string> notes;
};

class Mx5Writer
{
public:
    /// Return false from the progress callback to abort. Aborting during
    /// `Erase` or `Program` still leaves the ECU incomplete — the callback is a
    /// request to stop, not an undo. A callback emitted immediately before the
    /// first `Erase` request is the last safe cancellation point.
    using Progress = std::function<bool(const WriteProgress&)>;

    explicit Mx5Writer(IChannel& channel, cansdk::IsoTpConfig cfg = {0x7E0, 0x7E8});

    // --- individual steps (each transmits) ---------------------------------

    /// `B1 00 B2 00` — how many times this PCM has been programmed. Read it
    /// before writing: it is the only wear indicator the ECU offers.
    [[nodiscard]] Result<uint32_t> read_flash_counter();

    /// `34 00 00 80 00 00 0F F8 00`. The bytes are replayed verbatim from
    /// romdrop; the fields are read as address 0x8000 (the PCM's on-chip RAM
    /// base, 0xFFFF8000 truncated) and length 0xFF800 (0x1800 boot block plus
    /// 0xFE000 of flash — a full write, i.e. the maximum this declares).
    [[nodiscard]] Result<void> request_download();

    /// `36` + up to `block` bytes, repeated over `[data, data+size)`.
    ///
    /// `sequenced` selects the wire format of OUR loader's data stream
    /// (`sbl_speaks_seq()`): `36 <bsc> <sum32> <data>` answered by `76 <bsc>`,
    /// first block bsc 1, `sum32` the 32-bit sum of the block's big-endian words.
    /// A `76` echoing the PREVIOUS counter means the loader saw a replayed block;
    /// a `7F 36 74 <sum>` means the data under this counter is not this block's.
    /// Either way it programmed nothing, so the block is sent again (bounded,
    /// counted in `resent_blocks_`/`notes_`). The boot ROM and the stock Denso
    /// loader take the raw `36 <data>` form and must be driven with `false` —
    /// there a block is NEVER resent (GitHub #12).
    [[nodiscard]] Result<void> transfer(const uint8_t* data, std::size_t size, WriteStage stage,
                                        std::size_t progress_base, std::size_t progress_total,
                                        const Progress& progress, bool sequenced = false);

    /// Bring the ECU up (session + security) and upload a caller-supplied loader
    /// into RAM at 0xFFFF8000, leaving it running without sending calibration or
    /// `37`. The PCM copies exactly `kBootBlockSize` (0x1800) bytes and jumps to
    /// offset 0, so `sbl` is padded to that size (and rejected if larger).
    ///
    /// This low-level entry point is intended for a separately validated
    /// read-only loader. It rejects the embedded write-SBL because that loader
    /// starts erasing on the final upload frame; use `write_via_sbl()` for it.
    [[nodiscard]] Result<void> upload_loader(const std::vector<uint8_t>& sbl, const Progress& progress = {});

    /// `37`.
    [[nodiscard]] Result<void> transfer_exit();

    // --- the whole thing ---------------------------------------------------

    /// Execute `plan` against `image`. The image must already have correct
    /// checksums (mx5_rom::correct_checksums) — this does not silently fix
    /// them, because a tool that quietly rewrites your bytes is worse than one
    /// that refuses.
    ///
    /// Verification reads the written span back and compares. `verify` may be
    /// disabled only for tests; on a car it is the difference between "it
    /// worked" and "it probably worked".
    [[nodiscard]] WriteReport write(const std::vector<uint8_t>& image, const FlashPlan& plan, Progress progress = {},
                                    bool verify = true);

    /// Program the whole calibration region (0x2000..end of flash) by uploading
    /// OUR clean-room write-SBL (firmware/nc_sbl) into PCM RAM and driving it.
    ///
    /// Unlike write(), which replays the stock loader from the image's own boot
    /// block, this uses no Denso loader bytes: the uploaded SBL erases the 14
    /// calibration blocks itself — answering one `7F 36 78` per block before the
    /// final `76` — and then programs a running pointer starting at 0x2000. That
    /// pointer, not any address in the request, decides placement, so the stream
    /// is ALWAYS the full region `image[0x2000:end]`, never a differential span:
    /// send anything shorter and every byte lands at the wrong address.
    ///
    /// It does NOT read back in-session. The SBL has no read service; after a
    /// successful `37` it answers `77` and then lets the watchdog reboot the ECU
    /// into the new firmware (GitHub #16) — a failed write halts instead, because
    /// rebooting into a half-written firmware is worse. Either way byte-level
    /// verification means cycling the ignition and reading the ROM back, since the
    /// rebooted ECU sits in the bootloader. The report says so via
    /// `needs_power_cycle`; `ok` means the ECU accepted the whole stream and
    /// answered `77`, not that the bytes were confirmed.
    ///
    /// The erase begins on the loader's FINAL boot-block frame, so the front half
    /// is staged like the stock path: session/security/flash-counter/download and
    /// the loader-into-RAM frames are non-destructive; only from that final frame
    /// on (reported as `Program`) can a failure leave the ECU partially written
    /// (`ecu_may_be_partial`). A wrong key or a rejected `34` is thus reported as
    /// recoverable, not as a brick.
    ///
    /// BENCH-GATED: the F-ZTAT erase/program contract still has open questions
    /// (docs/mx5-fztat-api.md §8). Validated offline against an SBL emulator; do
    /// not point it at an ECU you cannot recover over the bench header.
    /// `start` selects a differential flash (GitHub #15): the loader erases only
    /// the blocks from there up and puts its running pointer at `start`, and the
    /// host streams `image[start:]`. It must be one of the 14 erase-block bases —
    /// use `sbl_start_for()` to derive one from a diff. The default, 0x2000, is
    /// the full region and the behaviour described above.
    ///
    /// Only OUR loader can be parameterised (it carries the patchable parameter);
    /// asking for a non-default start with any other blob is refused rather than
    /// silently flashed at the wrong offset.
    [[nodiscard]] WriteReport write_via_sbl(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                            Progress progress = {}, uint32_t start = kMinFlashStart);

    /// **Bench validation with no erase.** Program `data` at `address` using our
    /// loader in probe mode: it erases nothing, so the calibration is never at
    /// risk and a failure part-way leaves bytes nothing reads.
    ///
    /// This exercises everything a real write does except the erase — session,
    /// security, `34`, loader upload, `36` streaming, F-ZTAT programming, `37` —
    /// which makes it the right first test on a car or bench PCM.
    ///
    /// `image` is the ECU's CURRENT content, used to prove the target is safe:
    /// the span must be 128-byte aligned, already 0xFF, and outside every
    /// checksum range (`check_probe_target`). Anything else is refused before the
    /// ECU is touched. Only our loader can do this — it needs the mode parameter.
    ///
    /// Programming only clears 1 -> 0, so `data` can be written into erased flash
    /// but the region cannot be restored to 0xFF afterwards without erasing its
    /// whole 128 KB block. Pick a span you are content to leave written.
    [[nodiscard]] WriteReport probe_program(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                            uint32_t address, const std::vector<uint8_t>& data,
                                            Progress progress = {});

    /// **DESTRUCTIVE erase-path validation.** Erase one flash block (mode 2) and
    /// stop — no program stream. `block` MUST be the TOP erase base
    /// (`sbl_erase_bases().back()`, 0xE0000): the loader erases every base at or
    /// above `block`, so only the top erases a single block; any other target is
    /// refused. Unlike a probe this really erases, and every erase block on the NC
    /// overlaps a checksum range, so the block's checksums are invalid until it is
    /// re-flashed — bench only, recovery staged.
    ///
    /// The point is to *see* the erase: a read-back after this shows the block as
    /// 0xFF, which erase-then-restore-identical cannot prove (programming the
    /// original bytes back over a failed erase reads the same). `image` supplies
    /// the boot-block marker (its 0x1F68) and the generation check only.
    [[nodiscard]] WriteReport erase_block(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl,
                                          uint32_t block, Progress progress = {});

    /// **After a failed SBL write, before anyone touches the power:** find out what
    /// the loader recorded (mx5_postmortem.h). Non-destructive — nothing here
    /// erases or programs.
    ///
    /// Probes first: `22 0A` answered `62` means our loader is parked after a
    /// failure and serves its own record directly; `7F 22 xx` from it means it is
    /// still streaming (it did not fail — the host gave up first); a `7E` to
    /// TesterPresent means the boot ROM is back (the loader watchdog-reset or
    /// crashed), in which case the loader is re-uploaded in post-mortem mode (3)
    /// to read the previous run's record out of RAM, then `37` hands the PCM back
    /// to the boot ROM. Silence means hung/dead: nothing more can be learned
    /// without a power cycle, which erases the record — the report says so.
    ///
    /// `image` supplies the boot-block marker only; `sbl` must be our loader (it
    /// needs the mode parameter).
    [[nodiscard]] PostMortem post_mortem(const std::vector<uint8_t>& image, const std::vector<uint8_t>& sbl);

    [[nodiscard]] cansdk::IsoTpConfig& config()
    {
        return cfg_;
    }

    /// Bytes per `36` frame. SBL workflows require exactly 0x400; the setter is
    /// retained only so tests can verify that invalid framing is rejected before
    /// any ECU traffic.
    [[nodiscard]] std::size_t block_size() const
    {
        return block_size_;
    }
    void set_block_size(std::size_t n)
    {
        block_size_ = n;
    }

private:
    [[nodiscard]] Result<void> bring_up();
    /// Reset the per-write event log (`resent_blocks_`, `notes_`) at the start of
    /// a workflow; `finish_report` copies it into the report on every exit path.
    void begin_events();
    void finish_report(WriteReport& report) const;

    IChannel& channel_;
    cansdk::IsoTpConfig cfg_;
    std::size_t block_size_ = 0x400;
    std::size_t resent_blocks_ = 0;
    std::vector<std::string> notes_;
};

/// The embedded write-SBL blob (assets/mx5/nc_sbl.bin — our clean-room loader,
/// firmware/nc_sbl, baked in at build time). Empty only if the asset was missing
/// at build, in which case an SBL-driven write is unavailable. Hand it to
/// `Mx5Writer::write_via_sbl`.
[[nodiscard]] std::vector<uint8_t> embedded_sbl();

/// The erase-block bases our write-SBL can start a flash from, ascending. These
/// are the only legal values for `write_via_sbl`'s `start`.
[[nodiscard]] const std::vector<uint32_t>& sbl_erase_bases();

/// The largest erase-block base at or below the first byte that differs between
/// `current` and `wanted` — i.e. the start of the shortest differential flash
/// that still rewrites every changed byte. Returns kMinFlashStart when they
/// differ below the first base, or when either image is the wrong size (the safe
/// answer is always "flash everything"). Identical images also return
/// kMinFlashStart; check for equality first if you want to skip writing.
[[nodiscard]] uint32_t sbl_start_for(const std::vector<uint8_t>& current, const std::vector<uint8_t>& wanted);

/// Patch our loader's differential-flash parameter (found by its 'NCSB' magic).
/// Returns false when the blob carries no parameter block — a stock Denso loader,
/// or a build without one — in which case it must be flashed from kMinFlashStart.
/// `mode` is 0 for a normal erase+program run, 1 for a no-erase probe, 2 for an
/// erase-only run and 3 (`kSblModePostMortem`) to serve the black box and touch
/// no flash at all.
[[nodiscard]] bool patch_sbl_start(std::vector<uint8_t>& sbl, uint32_t start, uint32_t mode = 0);

/// True when the loader's parameter block carries the 'SEQ2' word after the mode:
/// its TransferData is `36 <bsc> <sum32> <data>` / `76 <bsc>` (see
/// firmware/nc_sbl/sbl.c, SBL_PROTO_SEQ), which lets the host detect a replayed
/// or stale block and re-send it. Older blobs, the stock Denso loader and the
/// boot ROM take the raw stream.
[[nodiscard]] bool sbl_speaks_seq(const std::vector<uint8_t>& sbl);

/// The flash's program granularity: 128 bytes, 128-aligned (FLASH_UNIT in
/// firmware/nc_sbl/flash.h). The smallest thing that can be programmed at all —
/// though changing a byte that is not already 0xFF still costs a whole erase
/// block, which on this part is 4 KB at the bottom and 128 KB at the top.
inline constexpr uint32_t kFlashUnit = 0x80;

/// A span of `image` that a probe write may target: already erased (all 0xFF) and
/// outside every checksum range, so programming it changes nothing the ECU reads
/// and needs no erase. Empty `reason` means it is safe.
struct ProbeTarget
{
    uint32_t address = 0;
    uint32_t length = 0;
    std::string reason; ///< why it is NOT safe; empty when it is
    [[nodiscard]] bool safe() const
    {
        return reason.empty();
    }
};

/// Check a candidate probe span against `image`: 128-byte aligned and sized,
/// inside the calibration region, entirely 0xFF, and touched by no checksum
/// range. This is what makes a probe write safe, so it is a hard gate rather
/// than advice.
[[nodiscard]] ProbeTarget check_probe_target(const std::vector<uint8_t>& image, uint32_t address, uint32_t length);

/// Scan `image` for the largest span that `check_probe_target` would accept.
/// `length` 0 means "report whatever is available". Handy for pointing a bench
/// test at a region without hand-picking one.
[[nodiscard]] ProbeTarget find_probe_target(const std::vector<uint8_t>& image, uint32_t length = 0);

/// The bytes a probe writes: `byte[i] = (i * 7 + 0x5A) & 0xFF`. Self-describing
/// (it encodes its own offset) so a read-back is checkable by eye, and defined
/// ONCE here so the writer and the verifier cannot drift apart.
[[nodiscard]] std::vector<uint8_t> probe_pattern(uint32_t length);

/// The result of checking a read-back against `probe_pattern`.
struct ProbeVerdict
{
    bool ok = false;
    uint32_t checked = 0;        ///< bytes compared
    uint32_t first_mismatch = 0; ///< absolute address of the first bad byte
    uint8_t expected = 0, got = 0;
    bool still_erased = false; ///< the span is all 0xFF: the write never landed
    std::string summary;       ///< one line, safe to print
};

/// Compare `readback` (a ROM read from the ECU after a probe) against the pattern
/// at `address`. Distinguishes "never written" (still 0xFF) from "written wrong",
/// because those mean very different things about the write path.
[[nodiscard]] ProbeVerdict verify_probe(const std::vector<uint8_t>& readback, uint32_t address, uint32_t length);

} // namespace canmatik::mx5
