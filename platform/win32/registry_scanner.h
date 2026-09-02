/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#pragma once

#include <vector>
#include "transport/device_info.h"

#ifndef _WIN32
#error "registry_scanner.h is a Windows-only header"
#endif

namespace canmatik
{

class RegistryScanner
{
public:
    [[nodiscard]] std::vector<DeviceInfo> scan();

private:
    std::vector<DeviceInfo> scan_view(unsigned long view_flag);

public:
};

} // namespace canmatik
