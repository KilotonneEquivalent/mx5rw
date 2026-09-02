/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace canmatik::mx5studio
{

enum class Severity
{
    Info,
    Warning,
    Error,
};

[[nodiscard]] inline const char* severity_name(Severity s)
{
    switch (s)
    {
    case Severity::Info:
        return "info";
    case Severity::Warning:
        return "warning";
    case Severity::Error:
        return "error";
    }
    return "?";
}

struct Progress
{
    std::size_t done = 0;
    std::size_t total = 0;
    std::string stage;

    [[nodiscard]] double fraction() const
    {
        return total > 0 ? static_cast<double>(done) / static_cast<double>(total) : 0.0;
    }
};

using ProgressFn = std::function<bool(const Progress&)>;

using LogFn = std::function<void(Severity, const std::string&)>;

} // namespace canmatik::mx5studio
