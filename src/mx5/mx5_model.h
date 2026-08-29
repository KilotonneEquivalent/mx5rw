#pragma once

/// @file mx5_model.h
/// Mx5Model — the seam that makes the MX-5 core modular across generations.
///
/// Everything that differs between an NC, an ND, and a future NE lives here in
/// one descriptor: ROM layout, diagnostic addressing, the programming session,
/// the security seed→key transform (and its salt), the checksum region, and the
/// cal-id prefixes used to auto-detect the generation. New code (the editor, the
/// writer, future models) takes an `Mx5Model` rather than hard-coded `kNc*`
/// constants, so adding the ND is "write `nd_model()`", not a refactor.
///
/// The existing NC constants in mx5_rom.h remain the source of truth; `nc_model()`
/// bundles them (a unit test pins the two together), so this abstraction is
/// additive and cannot drift from the validated read path.

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "cansdk/isotp.h"

namespace canmatik::mx5
{

/// The MX-5 generations we target (NC now; ND/NE as they are reversed).
enum class Mx5Generation : uint8_t
{
    NC, ///< 2005–2015 · Denso SH7058 · 1 MB big-endian
    ND, ///< 2015–2024 · (to be reversed)
    NE, ///< 2024+     · (to be reversed)
};

/// How a model computes/validates its internal checksums. NC uses Denso's
/// subtractive scheme; newer models may sign or checksum differently.
enum class ChecksumKind : uint8_t
{
    DensoSubtractive, ///< stored = 0x5AA5A55A − Σ(big-endian u32) over [start,end)
};

/// A complete description of one MX-5 generation's ECU. Portable/POD-ish: a few
/// scalars plus a `key_from_seed` hook so the security algorithm is pluggable.
struct Mx5Model
{
    // --- identity ---
    Mx5Generation generation = Mx5Generation::NC;
    std::string name; ///< "NC"
    std::string ecu;  ///< "Denso"
    std::string mcu;  ///< "Renesas SH7058"

    // --- ROM layout ---
    std::size_t rom_size = 0;       ///< expected image size
    std::size_t cal_id_address = 0; ///< where the cal-id string lives
    std::size_t cal_id_length = 0;  ///< cal-id length in bytes
    std::size_t crc_start = 0;      ///< identity-CRC / patch region start (header excluded)

    // --- internal checksum ---
    ChecksumKind checksum_kind = ChecksumKind::DensoSubtractive;
    std::size_t checksum_table_begin = 0;
    std::size_t checksum_table_end = 0;

    // --- diagnostics / flash protocol ---
    cansdk::IsoTpConfig isotp{};     ///< request/response CAN ids (NC: 0x7E0/0x7E8)
    uint8_t programming_session = 0; ///< session sub-function (NC: 0x85)
    uint8_t security_level = 0;      ///< requestSeed sub-function (NC: 0x01)
    uint16_t read_block_size = 0;    ///< bytes per 23-read block (NC: 0x400)

    // --- security seed → key ---
    std::size_t seed_len = 0;
    std::size_t key_len = 0;
    std::vector<uint8_t> security_salt; ///< NC: "MazdA" (0x4D 0x61 0x7A 0x64 0x41)
    std::function<std::vector<uint8_t>(const std::vector<uint8_t>&)> key_from_seed;

    // --- auto-detection ---
    std::vector<std::string> cal_id_prefixes; ///< NC LF-family: e.g. "L"

    /// Does this model own `cal_id` (by prefix)?
    [[nodiscard]] bool matches_cal_id(const std::string& cal_id) const;
};

/// The Mazda MX-5 NC model (Denso SH7058), bundling the validated constants and
/// the "MazdA"-salted seed/key.
[[nodiscard]] const Mx5Model& nc_model();

/// All models we currently know.
[[nodiscard]] std::vector<const Mx5Model*> known_models();

/// Pick the model that owns `cal_id` (by prefix), or nullptr if unknown.
[[nodiscard]] const Mx5Model* detect_model(const std::string& cal_id);

} // namespace canmatik::mx5
