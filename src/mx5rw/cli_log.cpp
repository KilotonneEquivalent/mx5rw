// mx5rw session log — see cli_log.h.

#include "mx5rw/cli_log.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <string>

#include "log.hpp" // TinyLog (third_party/tinylog)

namespace
{

bool g_open = false;
std::string g_pending; // the current, not yet newline-terminated line

std::string vformat(const char* fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    const int n = std::vsnprintf(nullptr, 0, fmt, ap2);
    va_end(ap2);
    if (n <= 0)
    {
        return {};
    }
    std::string out(static_cast<std::size_t>(n) + 1, '\0');
    std::vsnprintf(out.data(), out.size(), fmt, ap);
    out.resize(static_cast<std::size_t>(n));
    return out;
}

void log_line(const std::string& line)
{
    if (!g_open || line.empty())
    {
        return;
    }
    // TinyLog's file tracer writes the message verbatim after its timestamp,
    // so the line ending is ours to supply.
    Log::get().log(TraceSeverity::info, "{}\n", line);
}

/// Append console text to the pending line, emitting every completed line.
/// '\r' (progress overwrite) ends a line just like '\n'; "\r\n" is one ending.
void feed(const std::string& text)
{
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        const char c = text[i];
        if (c == '\r' || c == '\n')
        {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n')
            {
                ++i;
            }
            log_line(g_pending);
            g_pending.clear();
        }
        else
        {
            g_pending.push_back(c);
        }
    }
}

std::string stamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return buf;
}

} // namespace

std::string cli_log_open(const std::string& subcommand, int argc, char** argv)
{
    const std::string path = "mx5rw-" + subcommand + "-" + stamp() + ".log";
    try
    {
        auto& log = Log::get();
        log.reset_levels();
        log.set_level(TraceSeverity::info);
        log.configure(TraceType::file, path); // FileTracer throws if it cannot open
    }
    catch (const std::exception&)
    {
        Log::get().configure(TraceType::devnull);
        return {};
    }
    g_open = true;
    std::string cmdline;
    for (int i = 0; i < argc; ++i)
    {
        cmdline += (i ? " " : "") + std::string(argv[i]);
    }
    log_line("mx5rw session log — command: " + cmdline);
    return path;
}

void say(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const std::string text = vformat(fmt, ap);
    va_end(ap);
    std::fputs(text.c_str(), stdout);
    feed(text);
}

void say_flush()
{
    std::fflush(stdout);
    if (!g_pending.empty())
    {
        log_line(g_pending);
        g_pending.clear();
    }
}

void log_only(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const std::string text = vformat(fmt, ap);
    va_end(ap);
    say_flush();
    log_line(text);
}

void cli_log_close(int exit_code)
{
    if (!g_open)
    {
        return;
    }
    say_flush();
    log_line("exit code " + std::to_string(exit_code));
    g_open = false;
    Log::get().configure(TraceType::devnull); // closes the file tracer
}
