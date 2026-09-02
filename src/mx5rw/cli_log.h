/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <string>

std::string cli_log_open(const std::string& subcommand, int argc, char** argv);

void say(const char* fmt, ...);

void say_flush();

void log_only(const char* fmt, ...);

void cli_log_close(int exit_code);
