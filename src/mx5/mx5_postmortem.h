/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <cstdint>
#include <string>

namespace canmatik::mx5
{

enum class EcuState
{
    Unknown,
    Silent,
    SblParked,
    SblStreaming,
    Bootloader,
    Application,
};

[[nodiscard]] const char* ecu_state_name(EcuState s);

inline constexpr int kBbMagic = 0;
inline constexpr int kBbPhase = 1;
inline constexpr int kBbAddr = 2;
inline constexpr int kBbFubra = 3;
inline constexpr int kBbVector = 4;
inline constexpr int kBbExcCount = 5;
inline constexpr int kBbExcPc = 6;
inline constexpr int kBbFpfr = 7;
inline constexpr int kBbHeartbeat = 8;
inline constexpr int kBbCheck = 9;
inline constexpr int kBbSnapshot = 10;
inline constexpr int kBbSource = 11;
inline constexpr int kBbWords = 12;
inline constexpr uint32_t kBbMagicValue = 0x4E434242;
inline constexpr uint32_t kBbNoVector = 0xFFFFFFFF;
inline constexpr uint32_t kHeartbeatTickUs = 3277;

inline constexpr uint32_t kBbSourceNone = 0;
inline constexpr uint32_t kBbSourcePrimary = 1;
inline constexpr uint32_t kBbSourceMirror = 2;
inline constexpr uint32_t kBbSourceLive = 3;

inline constexpr uint32_t kSblModePostMortem = 3;

struct PostMortem
{
    EcuState state = EcuState::Unknown;
    bool ok = false;
    std::string error;
    bool have_record = false;
    uint32_t words[kBbWords] = {};
    std::string capture_path;
};

[[nodiscard]] const char* bb_phase_name(uint32_t phase);
[[nodiscard]] const char* sh2_vector_name(uint32_t vector);

[[nodiscard]] std::string describe_post_mortem(const PostMortem& pm, std::size_t sbl_size = 0);

[[nodiscard]] std::string describe_fztat_status(const std::string& err);

[[nodiscard]] std::string describe_fpfr_bits(uint32_t fpfr);

[[nodiscard]] std::string describe_sbl_exception(const std::string& err, std::size_t sbl_size = 0);

[[nodiscard]] std::string describe_sbl_verify_failure(const std::string& err);

} // namespace canmatik::mx5
