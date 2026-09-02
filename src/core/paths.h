/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <filesystem>
#include <string>

namespace canmatik
{

[[nodiscard]] inline std::filesystem::path path_from_utf8(const std::string& s)
{

    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

} // namespace canmatik
