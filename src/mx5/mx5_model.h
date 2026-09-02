/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "cansdk/isotp.h"

namespace canmatik::mx5
{

enum class Mx5Generation : uint8_t
{
    NC,
    ND,
    NE,
};

enum class ChecksumKind : uint8_t
{
    DensoSubtractive,
};

struct Mx5Model
{

    Mx5Generation generation = Mx5Generation::NC;
    std::string name;
    std::string ecu;
    std::string mcu;

    std::size_t rom_size = 0;
    std::size_t cal_id_address = 0;
    std::size_t cal_id_length = 0;
    std::size_t crc_start = 0;

    ChecksumKind checksum_kind = ChecksumKind::DensoSubtractive;
    std::size_t checksum_table_begin = 0;
    std::size_t checksum_table_end = 0;

    cansdk::IsoTpConfig isotp{};
    uint8_t programming_session = 0;
    uint8_t security_level = 0;
    uint16_t read_block_size = 0;

    std::size_t seed_len = 0;
    std::size_t key_len = 0;
    std::vector<uint8_t> security_salt;
    std::function<std::vector<uint8_t>(const std::vector<uint8_t>&)> key_from_seed;

    std::vector<std::string> cal_id_prefixes;

    [[nodiscard]] bool matches_cal_id(const std::string& cal_id) const;
};

[[nodiscard]] const Mx5Model& nc_model();

[[nodiscard]] std::vector<const Mx5Model*> known_models();

[[nodiscard]] const Mx5Model* detect_model(const std::string& cal_id);

} // namespace canmatik::mx5
