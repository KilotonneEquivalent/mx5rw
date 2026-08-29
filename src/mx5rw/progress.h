#pragma once

/// @file progress.h
/// Typed progress and log events shared by every MX-5 Studio workflow.
///
/// The library reports progress and messages through callbacks rather than
/// printing or owning a UI, so the ImGui front-end, the CLI, and the tests all
/// consume exactly the same events. Long operations are synchronous with a
/// progress callback; the caller decides threading.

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

/// One progress tick from a long-running operation.
struct Progress
{
    std::size_t done = 0;
    std::size_t total = 0;
    std::string stage; ///< "Reading ROM", "Verifying", …

    /// 0…1, or 0 when the total is unknown.
    [[nodiscard]] double fraction() const
    {
        return total > 0 ? static_cast<double>(done) / static_cast<double>(total) : 0.0;
    }
};

/// Progress callback. Return **false to cancel** the operation.
using ProgressFn = std::function<bool(const Progress&)>;

/// Log callback for human-readable status messages.
using LogFn = std::function<void(Severity, const std::string&)>;

} // namespace canmatik::mx5studio
