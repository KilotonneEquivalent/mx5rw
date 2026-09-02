/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <fstream>
#include <mutex>
#include <string>

namespace mx5gui
{

class Log
{
public:
    void open(const std::string& path);
    void line(const char* fmt, ...);
    void raw(const std::string& text);

    std::string snapshot();
    void clear();
    bool take_dirty();

private:
    std::mutex mu_;
    std::string text_;
    std::ofstream file_;
    bool dirty_ = false;
};

} // namespace mx5gui
