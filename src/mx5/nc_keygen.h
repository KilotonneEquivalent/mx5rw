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
#include <vector>

namespace nckey
{

struct Params
{
    std::array<uint8_t, 3> state{0xA9, 0x41, 0xC5};
    std::vector<uint8_t> salt{0x4D, 0x61, 0x7A, 0x64, 0x41};
    std::array<uint8_t, 2> poly{0x28, 0x90};
    int rounds = 0x40;
};

inline void shift_right(uint8_t* b, int n)
{
    for (int i = 0; i < n - 1; ++i)
    {
        b[i] = static_cast<uint8_t>((b[i] >> 1) | ((b[i + 1] & 1) << 7));
    }
    b[n - 1] = static_cast<uint8_t>(b[n - 1] >> 1);
}

inline std::array<uint8_t, 3> compute_key(const Params& p, const std::array<uint8_t, 3>& seed)
{
    uint8_t st[3] = {p.state[0], p.state[1], p.state[2]};

    const int blk = 3 + static_cast<int>(p.salt.size());

    uint8_t sb_stack[16];
    std::vector<uint8_t> sb_heap;
    uint8_t* sb = sb_stack;
    if (blk > static_cast<int>(sizeof(sb_stack)))
    {
        sb_heap.resize(static_cast<size_t>(blk));
        sb = sb_heap.data();
    }
    sb[0] = seed[0];
    sb[1] = seed[1];
    sb[2] = seed[2];
    for (size_t i = 0; i < p.salt.size(); ++i)
    {
        sb[3 + i] = p.salt[i];
    }

    for (int r = 0; r < p.rounds; ++r)
    {
        const uint8_t bit1 = sb[0] & 1;
        shift_right(sb, blk);
        const uint8_t bit2 = st[0] & 1;
        shift_right(st, 3);
        if (bit1 != bit2)
        {
            st[0] ^= p.poly[0];
            st[1] ^= p.poly[1];
            st[2] = static_cast<uint8_t>((st[2] | 0x80) ^ 0x10);
        }
    }

    const uint8_t b1 = st[0], b2 = st[1], b3 = st[2];
    std::array<uint8_t, 3> key{};
    key[0] = static_cast<uint8_t>((b2 << 4) | (b1 >> 4));
    key[2] = static_cast<uint8_t>((b1 << 4) | (b3 & 0x0F));
    key[1] = static_cast<uint8_t>((b2 & 0xF0) | (b3 >> 4));
    return key;
}

} // namespace nckey
