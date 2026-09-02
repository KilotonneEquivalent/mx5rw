/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

namespace mx5gui
{

struct Phrase
{
    const char* key;
    const char* text;
};

struct Language
{
    const char* code;
    const char* name;
    const Phrase* phrases;
    int count;
};

// Both defined by the generated translation table (tools/embed_lang.py).
const Language* languages();
int language_count();

void set_language(int index);
int current_language();

// The translation for `key` in the current language; English if the current
// language has no entry for it; the key itself if English has none either, so a
// missing phrase is visible rather than blank.
const char* tr(const char* key);

} // namespace mx5gui
