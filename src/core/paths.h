#pragma once

/// @file paths.h
/// UTF-8 correct filesystem paths.
///
/// On Windows, `std::ifstream(std::string)` / `fopen` open the file through the
/// process ANSI codepage, so a path with non-ASCII bytes (Cyrillic, accents…)
/// silently fails — and on the old msvcrt runtime `setlocale(".UTF-8")` cannot
/// even rescue it. Passing a `std::filesystem::path` instead routes through the
/// wide `_wfopen`/`CreateFileW` API, which is Unicode-correct regardless of the
/// codepage. This builds that path from a UTF-8 std::string, interpreting the
/// bytes as UTF-8 explicitly (not via the C locale), on every platform.
///
/// Use it at every file open: `std::ifstream f(path_from_utf8(s), ...)`.

#include <filesystem>
#include <string>

namespace canmatik
{

[[nodiscard]] inline std::filesystem::path path_from_utf8(const std::string& s)
{
    // std::filesystem::path from a char8_t sequence is defined to be UTF-8;
    // reinterpreting the char bytes is the standard, locale-independent idiom.
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

} // namespace canmatik
