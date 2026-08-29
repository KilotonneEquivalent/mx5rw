#pragma once

/// @file sdk_compat.h
/// Compatibility bridge for the extracted cansdk SDK (third_party/cansdk).
///
/// The CAN value types and transport interfaces — CanFrame, Result, IChannel,
/// units, the device types — moved into the cansdk SDK under namespace `cansdk`.
/// These two lines keep every old `canmatik::`-scoped name resolving, so no app
/// code had to change when the SDK was split out:
///   * `using namespace ::cansdk;`  makes bare `CanFrame`/`Result`/`IChannel`
///     (and `canmatik::CanFrame`) inside namespace canmatik resolve to the SDK.
///   * the `cansdk` alias makes `cansdk::X` and `canmatik::cansdk::X` resolve too.
/// The SDK header included here guarantees ::cansdk exists before the alias.

#include <cansdk/result.h>

namespace canmatik
{
using namespace ::cansdk;
namespace cansdk = ::cansdk;
} // namespace canmatik
