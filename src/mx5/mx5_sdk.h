#pragma once

// cansdk bridge for the mx5rw read/write core. Pulls in the SDK's Result and
// channel types and makes the bare, canmatik-scoped names (Result, IChannel, …)
// resolve to ::cansdk — so the core depends only on cansdk, not on CANmatik's
// core/ and transport/ compatibility shims. This header travels with mx5rw when
// it becomes its own repo; inside CANmatik it is equivalent to core/sdk_compat.h.

#include <cansdk/channel.h>
#include <cansdk/device_info.h>
#include <cansdk/device_provider.h>
#include <cansdk/result.h>

namespace canmatik
{
using namespace ::cansdk;
namespace cansdk = ::cansdk;
} // namespace canmatik
