#pragma once

/// @file log_macros.h
/// Standalone (tinylog-free) stub of CANmatik's logging macros, used only when
/// the mx5rw submodule builds its bundled J2534 platform on its own. CANmatik's
/// real log_macros.h wraps TinyLog; here the transport just runs quiet, so the
/// vendored platform needs nothing but cansdk and the Win32 API.
///
/// Every LOG_* the platform uses expands to a no-op that still consumes its
/// arguments in an unevaluated context, so they compile without warnings.

#define MX5RW_LOG_SINK(...) (void)sizeof(#__VA_ARGS__)

#ifndef LOG_INFO
#define LOG_INFO(...) MX5RW_LOG_SINK(__VA_ARGS__)
#endif
#ifndef LOG_DEBUG
#define LOG_DEBUG(...) MX5RW_LOG_SINK(__VA_ARGS__)
#endif
#ifndef LOG_CALL
#define LOG_CALL(...) MX5RW_LOG_SINK(__VA_ARGS__)
#endif
#ifndef LOG_WARNING
#define LOG_WARNING(...) MX5RW_LOG_SINK(__VA_ARGS__)
#endif
#ifndef LOG_ERROR
#define LOG_ERROR(...) MX5RW_LOG_SINK(__VA_ARGS__)
#endif
#ifndef LOG_CRITICAL
#define LOG_CRITICAL(...) MX5RW_LOG_SINK(__VA_ARGS__)
#endif
