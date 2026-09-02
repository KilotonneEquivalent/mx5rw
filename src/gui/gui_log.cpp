/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#include "gui/gui_log.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <string>

namespace mx5gui
{

namespace
{

std::string stamp()
{
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tm);
    return buf;
}

// The default ImGui font is ASCII-only, so the em dashes and curly quotes the
// core library writes would render as '?'. Fold them rather than ship a font.
std::string to_ascii(const std::string& in)
{
    static const struct
    {
        const char* utf8;
        const char* ascii;
    } kFolds[] = {
        {"\xE2\x80\x94", "-"},  {"\xE2\x80\x93", "-"},  {"\xE2\x80\x98", "'"},
        {"\xE2\x80\x99", "'"},  {"\xE2\x80\x9C", "\""}, {"\xE2\x80\x9D", "\""},
        {"\xE2\x80\xA6", "..."}, {"\xC2\xA0", " "},     {"\xC2\xB5", "u"},
        {"\xC2\xA7", "s"},
    };
    std::string out = in;
    for (const auto& f : kFolds)
    {
        for (std::size_t at = out.find(f.utf8); at != std::string::npos; at = out.find(f.utf8, at))
        {
            out.replace(at, std::char_traits<char>::length(f.utf8), f.ascii);
        }
    }
    for (char& c : out)
    {
        if (static_cast<unsigned char>(c) > 0x7F)
        {
            c = '?';
        }
    }
    return out;
}

} // namespace

void Log::open(const std::string& path)
{
    std::lock_guard<std::mutex> lock(mu_);
    file_.open(path, std::ios::app);
    if (file_)
    {
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char buf[64];
        std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
        file_ << "\n=== mx5rw session " << buf << " ===\n";
        file_.flush();
    }
}

void Log::line(const char* fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    raw(buf);
}

void Log::raw(const std::string& text)
{
    std::lock_guard<std::mutex> lock(mu_);
    const std::string entry = "[" + stamp() + "] " + to_ascii(text) + "\n";
    text_ += entry;
    dirty_ = true;
    if (file_)
    {
        file_ << entry;
        file_.flush();
    }
}

std::string Log::snapshot()
{
    std::lock_guard<std::mutex> lock(mu_);
    return text_;
}

void Log::clear()
{
    std::lock_guard<std::mutex> lock(mu_);
    text_.clear();
    dirty_ = true;
}

bool Log::take_dirty()
{
    std::lock_guard<std::mutex> lock(mu_);
    const bool was = dirty_;
    dirty_ = false;
    return was;
}

} // namespace mx5gui
