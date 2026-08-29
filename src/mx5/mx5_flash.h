#pragma once

/// @file mx5_flash.h
/// Mx5Flash — read a Mazda MX-5 PCM's ROM over any IChannel.
///
/// The full read sequence, recovered from the romdrop decompile (and needing no
/// Secondary BootLoader — the SBL is only for writing):
///
///   1. TesterPresent            `3E 01`            -> `7E`
///   2. Diagnostic session       `10 85`            -> `50 85`
///   3. SecurityAccess           `27 01` -> seed(3), key = NcSeedKey(seed),
///                               `27 02 <key3>`     -> `67 02`
///   4. ReadMemoryByAddress      `23 <addr:4 BE> <len:2 BE>` -> `63 <data>`,
///      looped over the 1 MB flash in 0x400-byte blocks.
///
/// Transport-agnostic: works over J2534, ELM327, or any other IChannel.
/// Read-only; it changes nothing on the ECU. Writing (which needs the SBL,
/// checksum correction and a flash-counter step) is deliberately not here yet.

#include <cstdint>
#include <functional>
#include <vector>

#include "cansdk/isotp.h"
#include "mx5/mx5_sdk.h"
#include "mx5/mx5_rom.h"

namespace canmatik::mx5
{

class Mx5Flash
{
public:
    /// @param cfg Diagnostic addressing — the NC PCM answers on 0x7E0/0x7E8.
    explicit Mx5Flash(IChannel& channel, cansdk::IsoTpConfig cfg = {0x7E0, 0x7E8});

    // --- individual steps (each transmits) --------------------------------
    [[nodiscard]] Result<void> tester_present(); // 3E 01
    [[nodiscard]] Result<void> enter_session();  // 10 85
    [[nodiscard]] Result<void> unlock();         // 27 seed/key via NcSeedKey
    [[nodiscard]] Result<std::vector<uint8_t>> read_block(uint32_t address, uint16_t length); // 23 …

    /// Engine speed in rpm, via OBD-II mode 01 PID 0x0C (`01 0C` -> `41 0C A B`,
    /// rpm = (256*A + B) / 4). Zero = stopped. Works in the default session, so
    /// call it before a programming session — a running engine cannot be
    /// flashed.
    [[nodiscard]] Result<int> engine_rpm(); // 01 0C

    /// Control-module (battery) voltage via OBD-II mode 01 PID 0x42
    /// (`01 42` -> `41 42 A B`, V = (256*A + B)/1000). Read it before a
    /// programming session and refuse to flash under ~12 V: a brown-out during a
    /// 128 KB erase can brick the ECU (GitHub #8).
    [[nodiscard]] Result<double> battery_voltage(); // 01 42

    /// The ECU's own calibration id via ReadDataByIdentifier `22 E6 11` — empty
    /// if it could not be read. Compare it to the image's cal-id before flashing:
    /// writing a mismatched calibration can brick the ECU (GitHub #9). Response
    /// format to be confirmed on the bench — treat a difference as
    /// advisory-plus-confirm, not a hard machine truth.
    [[nodiscard]] std::string ecu_cal_id(); // 22 E6 11

    /// Progress/cancel callback: (bytes_done, bytes_total) -> keep going?
    using Progress = std::function<bool(std::size_t, std::size_t)>;

    /// Full sequence: session, unlock, then read the whole 1 MB in 0x400 blocks.
    /// Returns the ROM image. `progress` may cancel by returning false.
    [[nodiscard]] Result<std::vector<uint8_t>> read_rom(Progress progress = {});

    [[nodiscard]] cansdk::IsoTpConfig& config()
    {
        return cfg_;
    }

private:
    IChannel& channel_;
    cansdk::IsoTpConfig cfg_;
};

} // namespace canmatik::mx5
