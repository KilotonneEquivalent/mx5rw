/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include "platform/win32/j2534_defs.h"
#include <string>

#ifndef _WIN32
#error "j2534_dll_loader.h is a Windows-only header"
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace canmatik
{

class J2534DllLoader
{
public:
    J2534DllLoader() = default;
    ~J2534DllLoader();

    J2534DllLoader(const J2534DllLoader&) = delete;
    J2534DllLoader& operator=(const J2534DllLoader&) = delete;
    J2534DllLoader(J2534DllLoader&& other) noexcept;
    J2534DllLoader& operator=(J2534DllLoader&& other) noexcept;

    void load(const std::string& dll_path);

    void unload();

    [[nodiscard]] bool is_loaded() const
    {
        return module_ != nullptr;
    }

    [[nodiscard]] const std::string& path() const
    {
        return path_;
    }

    j2534::PassThruOpen_t PassThruOpen = nullptr;
    j2534::PassThruClose_t PassThruClose = nullptr;
    j2534::PassThruConnect_t PassThruConnect = nullptr;
    j2534::PassThruDisconnect_t PassThruDisconnect = nullptr;
    j2534::PassThruReadMsgs_t PassThruReadMsgs = nullptr;
    j2534::PassThruWriteMsgs_t PassThruWriteMsgs = nullptr;
    j2534::PassThruStartMsgFilter_t PassThruStartMsgFilter = nullptr;
    j2534::PassThruStopMsgFilter_t PassThruStopMsgFilter = nullptr;
    j2534::PassThruStartPeriodicMsg_t PassThruStartPeriodicMsg = nullptr;
    j2534::PassThruStopPeriodicMsg_t PassThruStopPeriodicMsg = nullptr;
    j2534::PassThruIoctl_t PassThruIoctl = nullptr;
    j2534::PassThruReadVersion_t PassThruReadVersion = nullptr;
    j2534::PassThruGetLastError_t PassThruGetLastError = nullptr;

private:
    HMODULE module_ = nullptr;
    std::string path_;

    [[nodiscard]] FARPROC resolve(const char* name) const;
};

} // namespace canmatik
