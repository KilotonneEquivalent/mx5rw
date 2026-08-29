#pragma once

/// @file mx5_storage.h
/// Reading and writing a single calibration cell of a given storage type at a
/// byte address in a ROM image. The MX-5 defs use exactly four storage types —
/// `float`, `uint8`, `uint16`, `uint32` — all big-endian (the SH7058 is big-
/// endian and has an FPU, so most tables are 32-bit floats).
///
/// Cells are read as a `double` "raw" value; the definition's `toexpr` then maps
/// raw→engineering (see mx5_expr.h). For float storage the raw value *is* the
/// engineering value and `toexpr` is usually identity.

#include <cstddef>
#include <cstdint>
#include <string>

#include "mx5/mx5_sdk.h"

namespace canmatik::mx5
{

/// The storage types found across the MX-5 definition set.
enum class StorageType : uint8_t
{
    UInt8,
    UInt16,
    UInt32,
    Float32,
};

/// Parse an EcuFlash `storagetype` string ("uint8"/"uint16"/"uint32"/"float").
[[nodiscard]] Result<StorageType> storage_from_string(const std::string& s);

/// Canonical name (matches the def strings).
[[nodiscard]] const char* storage_name(StorageType t);

/// Size in bytes of one cell.
[[nodiscard]] std::size_t storage_size(StorageType t);

/// Read one raw cell value at `addr`. `big_endian` follows the def's `endian`
/// (MX-5 = big). The caller guarantees `addr + storage_size(t) <= rom size`.
[[nodiscard]] double read_raw(const uint8_t* rom, std::size_t addr, StorageType t, bool big_endian);

/// Write one raw cell value at `addr`. Integer types round to nearest and clamp
/// to the type's range; float is stored as IEEE-754 float32. The caller
/// guarantees the address is in range.
void write_raw(uint8_t* rom, std::size_t addr, StorageType t, bool big_endian, double raw);

} // namespace canmatik::mx5
