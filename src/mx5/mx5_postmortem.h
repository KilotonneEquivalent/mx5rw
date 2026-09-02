#pragma once

/// @file mx5_postmortem.h
/// What our write-SBL recorded before an erase/program went wrong, and how to
/// read it back without a power cycle.
///
/// The loader (firmware/nc_sbl) keeps a small checksummed "black box" in PCM RAM
/// (blackbox.h): the phase it reached, the block/unit it was working on, how
/// often the on-chip F-ZTAT routine called back, any CPU exception (vector + PC)
/// the routine's last status word, and a run-time clock: the loader runs the
/// WDT as the boot ROM does, a free-running 3.28 ms interval timer whose every
/// overflow toggles the external-supervisor heartbeat pin (F738 bit 15) and is
/// counted. RAM survives a reset, so after a write that went silent mid-erase
/// there are three things worth knowing and one way to learn them:
///
///   - Is the loader still there? A loader that refused a step parks itself and
///     answers `22 <idx>` with its own record (source 3). One that crashed or
///     reset is gone, and the boot ROM answers TesterPresent instead.
///   - If the boot ROM is back, re-upload the loader in post-mortem mode (3): it
///     touches no flash and serves the PREVIOUS run's record straight from RAM,
///     plus the reset/flash registers as it found them at entry. (RSTCSR.WOVF is
///     among them, but the boot ROM's own start-up clears it — bench, 2026-09-02 —
///     so it is only ever a witness when it is set.)
///   - A power cycle clears all of it. Read first, then cycle.
///
/// Word layout and phase numbers mirror firmware/nc_sbl/blackbox.h; renumbering
/// there breaks the decoder here.

#include <cstdint>
#include <string>

namespace canmatik::mx5
{

/// What answered when we came back to look.
enum class EcuState
{
    Unknown,    ///< no probe was made, or an answer we could not classify
    Silent,     ///< nothing answered: hung, dead, or powered off
    SblParked,  ///< our loader halted after a failure and served its own record
    SblStreaming, ///< our loader is alive and still waiting for 36 data — it did NOT fail
    Bootloader, ///< the boot ROM answered TesterPresent: the loader is gone (reset from outside, or crashed)
    Application, ///< the application firmware answers (it serves 23): a healthy PCM, or the previous run completed
};

[[nodiscard]] const char* ecu_state_name(EcuState s);

/// Black-box word indices (blackbox.h). Words 0..9 are the record, 10 the entry
/// register snapshot, 11 where the record came from.
inline constexpr int kBbMagic = 0;
inline constexpr int kBbPhase = 1;
inline constexpr int kBbAddr = 2;
inline constexpr int kBbFubra = 3;
inline constexpr int kBbVector = 4;
inline constexpr int kBbExcCount = 5;
inline constexpr int kBbExcPc = 6;
inline constexpr int kBbFpfr = 7;
inline constexpr int kBbHeartbeat = 8; ///< 3.28 ms WDT overflows seen, each one a heartbeat-pin toggle: loader run time
inline constexpr int kBbCheck = 9;
inline constexpr int kBbSnapshot = 10;
inline constexpr int kBbSource = 11;
inline constexpr int kBbWords = 12;
inline constexpr uint32_t kBbMagicValue = 0x4E434242; ///< 'NCBB'
inline constexpr uint32_t kBbNoVector = 0xFFFFFFFF;
inline constexpr uint32_t kHeartbeatTickUs = 3277; ///< 256 WDT counts * 512 / 40 MHz

/// Record sources (word 10).
inline constexpr uint32_t kBbSourceNone = 0;
inline constexpr uint32_t kBbSourcePrimary = 1;
inline constexpr uint32_t kBbSourceMirror = 2;
inline constexpr uint32_t kBbSourceLive = 3;

/// Our loader's mode parameter value for a post-mortem upload (sbl.c).
inline constexpr uint32_t kSblModePostMortem = 3;

/// The result of `Mx5Writer::post_mortem()`.
struct PostMortem
{
    EcuState state = EcuState::Unknown;
    bool ok = false;    ///< a record was read (state is SblParked, Bootloader or Application)
    std::string error;  ///< why not, when !ok; a note when ok
    bool have_record = false; ///< words[0] is the magic: a run's record was actually found
    uint32_t words[kBbWords] = {};
    std::string capture_path; ///< CAN trace of the post-mortem exchange, when captured
};

[[nodiscard]] const char* bb_phase_name(uint32_t phase);
[[nodiscard]] const char* sh2_vector_name(uint32_t vector);

/// Multi-line, printable account of a post-mortem: state, phase, address,
/// callback count, exception, FPFR bits, WOVF and the other register bits.
/// `sbl_size` (the loader image length) lets a RAM PC be reported as an offset
/// into nc_sbl.bin; pass 0 to skip that.
[[nodiscard]] std::string describe_post_mortem(const PostMortem& pm, std::size_t sbl_size = 0);

/// Name the FPFR bits (SH7058 HM §23.4.3) in an error text carrying the loader's
/// `7F 36 <nrc> <4-byte FPFR>` — cansdk surfaces the trailing bytes as
/// "[data: b3 b2 b1 b0]". Empty when the text carries no 4-byte word.
[[nodiscard]] std::string describe_fztat_status(const std::string& err);

/// Same, for FPFR as a number: "" when zero, else one "    bit: meaning" line per set bit.
[[nodiscard]] std::string describe_fpfr_bits(uint32_t fpfr);

/// Decode our loader's NRC 0x67 "fatal CPU exception" — the error text reads
/// "NRC 0x67 (...) on service 0x36 [data: vv p2 p1 p0]" with the vector and the
/// low 24 bits of the faulting PC (the loader drops the top byte; RAM is
/// 0xFFFFxxxx, flash 0x000xxxxx). Empty when the text is not one of these.
[[nodiscard]] std::string describe_sbl_exception(const std::string& err, std::size_t sbl_size = 0);

/// Decode our loader's NRC 0x68 "programmed unit does not read back as sent" —
/// `7F 36 68 <flash address of the first mismatching byte>`. The F-ZTAT routine
/// reported success; the flash disagrees. Empty when the text is not one of these.
[[nodiscard]] std::string describe_sbl_verify_failure(const std::string& err);

} // namespace canmatik::mx5
