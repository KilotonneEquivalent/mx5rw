/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lavrentiy Ivanov <laffkin@gmail.com>
 * See LICENSE.
 */

#pragma once

#include <string>

std::string cli_log_open(const std::string& subcommand, int argc, char** argv);

void say(const char* fmt, ...);

void say_flush();

void log_only(const char* fmt, ...);

void cli_log_close(int exit_code);
