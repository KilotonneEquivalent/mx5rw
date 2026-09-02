#pragma once

// The CLI's session log: everything mx5rw prints during a read/write, start to
// finish, also lands in mx5rw-<cmd>-<stamp>.log (TinyLog file tracer) beside the
// CAN traces. A bench failure then comes with its own transcript instead of a
// terminal scrollback that may or may not have been saved.
//
// CLI only: the mx5rw library is portable and never includes log.hpp.

#include <string>

/// Open the session log for `subcommand` in the current directory and record
/// the command line. Returns the log path, or empty when it could not be
/// opened (the CLI still runs, console only).
std::string cli_log_open(const std::string& subcommand, int argc, char** argv);

/// printf to stdout AND the session log. The log gets whole lines: text is held
/// until '\n' (or '\r', so progress updates log as lines too), so a line built
/// from several calls is one log entry.
void say(const char* fmt, ...);

/// Push any partial line to the log now — call before a prompt reads stdin so
/// the prompt and the answer do not run together.
void say_flush();

/// Log only, nothing on the console: the answer typed at a prompt, timings,
/// the exit code.
void log_only(const char* fmt, ...);

/// Record the exit code and close the log. Safe to call when no log is open.
void cli_log_close(int exit_code);
