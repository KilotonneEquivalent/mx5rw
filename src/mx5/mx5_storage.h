/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "mx5/mx5_sdk.h"

namespace canmatik::mx5
{

enum class StorageType : uint8_t
{
    UInt8,
    UInt16,
    UInt32,
    Float32,
};

[[nodiscard]] Result<StorageType> storage_from_string(const std::string& s);

[[nodiscard]] const char* storage_name(StorageType t);

[[nodiscard]] std::size_t storage_size(StorageType t);

[[nodiscard]] double read_raw(const uint8_t* rom, std::size_t addr, StorageType t, bool big_endian);

void write_raw(uint8_t* rom, std::size_t addr, StorageType t, bool big_endian, double raw);

} // namespace canmatik::mx5
