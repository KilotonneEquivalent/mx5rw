/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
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
