/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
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
