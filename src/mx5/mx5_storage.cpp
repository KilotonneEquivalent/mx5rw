/// @file mx5_storage.cpp
/// @see mx5_storage.h

#include "mx5/mx5_storage.h"

#include <cmath>
#include <cstring>

namespace canmatik::mx5
{

namespace
{

/// Assemble `n` bytes at `p` into a uint32, honouring byte order.
uint32_t load_uint(const uint8_t* p, std::size_t n, bool big_endian)
{
    uint32_t v = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        const uint8_t b = big_endian ? p[i] : p[n - 1 - i];
        v = (v << 8) | b;
    }
    return v;
}

/// Store the low `n` bytes of `v` at `p`, honouring byte order.
void store_uint(uint8_t* p, std::size_t n, bool big_endian, uint32_t v)
{
    for (std::size_t i = 0; i < n; ++i)
    {
        const uint8_t b = static_cast<uint8_t>((v >> (8 * (n - 1 - i))) & 0xFF);
        if (big_endian)
        {
            p[i] = b;
        }
        else
        {
            p[n - 1 - i] = b;
        }
    }
}

uint32_t clamp_to(double raw, uint32_t max)
{
    const double r = std::llround(raw);
    if (r <= 0.0)
    {
        return 0;
    }
    if (r >= static_cast<double>(max))
    {
        return max;
    }
    return static_cast<uint32_t>(r);
}

} // namespace

Result<StorageType> storage_from_string(const std::string& s)
{
    if (s == "uint8")
    {
        return StorageType::UInt8;
    }
    if (s == "uint16")
    {
        return StorageType::UInt16;
    }
    if (s == "uint32")
    {
        return StorageType::UInt32;
    }
    if (s == "float")
    {
        return StorageType::Float32;
    }
    return Result<StorageType>::error("unsupported storagetype '" + s + "'");
}

const char* storage_name(StorageType t)
{
    switch (t)
    {
    case StorageType::UInt8:
        return "uint8";
    case StorageType::UInt16:
        return "uint16";
    case StorageType::UInt32:
        return "uint32";
    case StorageType::Float32:
        return "float";
    }
    return "?";
}

std::size_t storage_size(StorageType t)
{
    switch (t)
    {
    case StorageType::UInt8:
        return 1;
    case StorageType::UInt16:
        return 2;
    case StorageType::UInt32:
    case StorageType::Float32:
        return 4;
    }
    return 0;
}

double read_raw(const uint8_t* rom, std::size_t addr, StorageType t, bool big_endian)
{
    const uint8_t* p = rom + addr;
    switch (t)
    {
    case StorageType::UInt8:
        return static_cast<double>(p[0]);
    case StorageType::UInt16:
        return static_cast<double>(load_uint(p, 2, big_endian));
    case StorageType::UInt32:
        return static_cast<double>(load_uint(p, 4, big_endian));
    case StorageType::Float32:
    {
        const uint32_t bits = load_uint(p, 4, big_endian);
        float f = 0.0f;
        std::memcpy(&f, &bits, sizeof(f));
        return static_cast<double>(f);
    }
    }
    return 0.0;
}

void write_raw(uint8_t* rom, std::size_t addr, StorageType t, bool big_endian, double raw)
{
    uint8_t* p = rom + addr;
    switch (t)
    {
    case StorageType::UInt8:
        p[0] = static_cast<uint8_t>(clamp_to(raw, 0xFF));
        return;
    case StorageType::UInt16:
        store_uint(p, 2, big_endian, clamp_to(raw, 0xFFFF));
        return;
    case StorageType::UInt32:
        store_uint(p, 4, big_endian, clamp_to(raw, 0xFFFFFFFFu));
        return;
    case StorageType::Float32:
    {
        const float f = static_cast<float>(raw);
        uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        store_uint(p, 4, big_endian, bits);
        return;
    }
    }
}

} // namespace canmatik::mx5
