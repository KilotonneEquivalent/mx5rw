/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
 */

#pragma once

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
