#pragma once

/// @file mx5_readfast.h
/// Mx5FastReader — dump the MX-5 NC PCM's flash *fast*, via our own uploaded
/// read-SBL, instead of the stock `23` block reads.
///
/// The stock full read (Mx5Flash::read_rom) is a request→response ping-pong: the
/// host asks for each 0x400 block and waits, so ~1 MB reads slowly. This path
/// uploads our Secondary Boot Loader (firmware/nc_sbl, engine off), which then
/// *streams* flash back as multi-frame ISO-TP — far fewer round trips, close to
/// the 500 kbit/s bus ceiling (~40–60 s for the full 1 MB).
///
/// It speaks the **same** `23 <addr:4> <len:2>` → `63 <data>` protocol the stock
/// firmware does (by design — see firmware/nc_sbl/sbl.c), so the read loop reuses
/// Mx5Flash::read_block verbatim; the only extra step is uploading the loader.
///
/// **Non-destructive**: no erase, no program. Its one cost over the slow read is
/// that it runs our code from RAM, so it needs a programming session to upload —
/// which is why the UI keeps the slow read as the default, proven fallback.
///
/// Bench-unproven until validated against the known-good `23` reference read.

#include <cstdint>
#include <functional>
#include <vector>

#include "cansdk/isotp.h"
#include "mx5/mx5_sdk.h"

namespace canmatik::mx5
{

/// The embedded read-SBL blob (assets/mx5/nc_sbl.bin, built by
/// firmware/nc_sbl/build.sh and baked in at compile time). Empty only if the
/// asset was absent at build — in which case fast read is unavailable and the
/// caller should fall back to the slow read.
[[nodiscard]] std::vector<uint8_t> embedded_read_sbl();

class Mx5FastReader
{
public:
    /// @param sbl The read-SBL blob (usually embedded_read_sbl()).
    Mx5FastReader(IChannel& channel, std::vector<uint8_t> sbl, cansdk::IsoTpConfig cfg = {0x7E0, 0x7E8});

    /// Progress/cancel callback: (bytes_done, bytes_total) -> keep going?
    using Progress = std::function<bool(std::size_t, std::size_t)>;

    /// Upload the SBL, then stream the whole 1 MB back through it. `progress`
    /// may cancel. Non-destructive.
    [[nodiscard]] Result<std::vector<uint8_t>> read_rom(Progress progress = {});

    /// Bytes requested per `23` — up to 0xFFE (the ISO-TP single-message cap).
    /// Bigger = fewer round trips. Default 0x800.
    void set_block_size(uint16_t n)
    {
        block_size_ = n;
    }

private:
    IChannel& channel_;
    std::vector<uint8_t> sbl_;
    cansdk::IsoTpConfig cfg_;
    uint16_t block_size_ = 0x800;
};

} // namespace canmatik::mx5
