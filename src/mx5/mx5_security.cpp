/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#include "mx5/mx5_security.h"

#include <array>
#include <string>

namespace canmatik::mx5
{

namespace
{

void shift_right(uint8_t* buf, int n)
{
    for (int i = 0; i < n - 1; ++i)
    {
        buf[i] = static_cast<uint8_t>((buf[i] >> 1) | ((buf[i + 1] & 1) << 7));
    }
    buf[n - 1] = static_cast<uint8_t>(buf[n - 1] >> 1);
}

} // namespace

std::array<uint8_t, 3> nc_seed_to_key(const std::array<uint8_t, 3>& seed)
{

    uint8_t st[3] = {0xA9, 0x41, 0xC5};
    uint8_t sb[8] = {seed[0], seed[1], seed[2], 0x4D, 0x61, 0x7A, 0x64, 0x41};

    for (int round = 0; round < 0x40; ++round)
    {
        const uint8_t bit1 = sb[0] & 1;
        shift_right(sb, 8);
        const uint8_t bit2 = st[0] & 1;
        shift_right(st, 3);
        if (bit1 != bit2)
        {
            st[0] ^= 0x28;
            st[1] ^= 0x90;
            st[2] = static_cast<uint8_t>((st[2] | 0x80) ^ 0x10);
        }
    }

    const uint8_t b1 = st[0];
    const uint8_t b2 = st[1];
    const uint8_t b3 = st[2];
    std::array<uint8_t, 3> key{};
    key[0] = static_cast<uint8_t>((b2 << 4) | (b1 >> 4));
    key[2] = static_cast<uint8_t>((b1 << 4) | (b3 & 0x0F));
    key[1] = static_cast<uint8_t>((b2 & 0xF0) | (b3 >> 4));
    return key;
}

std::optional<SecurityBlock> find_security_block(const std::vector<uint8_t>& rom)
{

    if (rom.size() < 16)
    {
        return std::nullopt;
    }
    for (std::size_t off = 0x2000; off + 16 <= rom.size(); ++off)
    {
        if (rom[off + 5] != 0xFF || rom[off + 6] != 0xFF || rom[off + 7] != 0xFF)
        {
            continue;
        }
        if (rom[off + 11] != 0xA3 || rom[off + 12] != 0x95 || rom[off + 13] != 0x82 || rom[off + 14] != 0xFF ||
            rom[off + 15] != 0xFF)
        {
            continue;
        }
        SecurityBlock b;
        b.offset = off;
        for (int i = 0; i < 5; ++i)
        {
            b.salt[static_cast<std::size_t>(i)] = rom[off + static_cast<std::size_t>(i)];
        }

        b.lfsr = {rom[off + 10], rom[off + 9], rom[off + 8]};
        const std::array<uint8_t, 5> stock_salt = {0x4D, 0x61, 0x7A, 0x64, 0x41};
        const std::array<uint8_t, 3> stock_lfsr = {0xA9, 0x41, 0xC5};
        b.is_stock = (b.salt == stock_salt && b.lfsr == stock_lfsr);
        return b;
    }
    return std::nullopt;
}

std::optional<SecurityBlock> set_security_block(std::vector<uint8_t>& rom, const std::array<uint8_t, 5>& salt,
                                                const std::array<uint8_t, 3>& lfsr)
{
    const auto found = find_security_block(rom);
    if (!found)
    {
        return std::nullopt;
    }
    const std::size_t off = found->offset;

    for (std::size_t i = 0; i < 5; ++i)
    {
        rom[off + i] = salt[i];
    }

    rom[off + 8] = lfsr[2];
    rom[off + 9] = lfsr[1];
    rom[off + 10] = lfsr[0];

    return find_security_block(rom);
}

std::optional<SecurityBlock> reset_security_block(std::vector<uint8_t>& rom)
{
    return set_security_block(rom, {0x4D, 0x61, 0x7A, 0x64, 0x41}, {0xA9, 0x41, 0xC5});
}

Result<std::vector<uint8_t>> NcSeedKey::compute(const std::vector<uint8_t>& seed) const
{
    if (seed.size() != 3)
    {
        return Result<std::vector<uint8_t>>::error("Mazda NC seed must be 3 bytes, got " + std::to_string(seed.size()));
    }
    const auto key = nc_seed_to_key({seed[0], seed[1], seed[2]});
    return std::vector<uint8_t>{key[0], key[1], key[2]};
}

} // namespace canmatik::mx5
