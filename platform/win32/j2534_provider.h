/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include "transport/device_provider.h"
#include "platform/win32/j2534_dll_loader.h"
#include "platform/win32/registry_scanner.h"

#include <memory>
#include <string>

namespace canmatik
{

class J2534Provider : public IDeviceProvider
{
public:
    J2534Provider() = default;
    ~J2534Provider() override;

    std::vector<DeviceInfo> enumerate() override;

    std::unique_ptr<IChannel> connect(const DeviceInfo& dev) override;

    void disconnect();

    [[nodiscard]] unsigned long device_id() const
    {
        return device_id_;
    }

    [[nodiscard]] bool is_connected() const
    {
        return connected_;
    }

    [[nodiscard]] J2534DllLoader* dll()
    {
        return &dll_;
    }

    struct VersionInfo
    {
        std::string firmware;
        std::string dll;
        std::string api;
    };
    [[nodiscard]] VersionInfo read_version() const;

private:
    RegistryScanner scanner_;
    J2534DllLoader dll_;
    unsigned long device_id_ = 0;
    bool connected_ = false;
};

} // namespace canmatik
