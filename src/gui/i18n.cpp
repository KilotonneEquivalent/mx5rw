/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#include "gui/i18n.h"

#include <cstring>

namespace mx5gui
{

namespace
{

int g_current = 0;

const char* lookup(int lang, const char* key)
{
    if (lang < 0 || lang >= language_count())
    {
        return nullptr;
    }
    const Language& l = languages()[lang];
    // The generator sorts by key, so this is a binary search.
    int lo = 0, hi = l.count - 1;
    while (lo <= hi)
    {
        const int mid = lo + (hi - lo) / 2;
        const int cmp = std::strcmp(l.phrases[mid].key, key);
        if (cmp == 0)
        {
            return l.phrases[mid].text;
        }
        if (cmp < 0)
        {
            lo = mid + 1;
        }
        else
        {
            hi = mid - 1;
        }
    }
    return nullptr;
}

} // namespace

void set_language(int index)
{
    if (index >= 0 && index < language_count())
    {
        g_current = index;
    }
}

int current_language()
{
    return g_current;
}

const char* tr(const char* key)
{
    if (const char* t = lookup(g_current, key))
    {
        return t;
    }
    if (g_current != 0)
    {
        if (const char* t = lookup(0, key))
        {
            return t;
        }
    }
    return key;
}

} // namespace mx5gui
