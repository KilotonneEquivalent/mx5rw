/// @file capturing_channel.cpp
/// @see capturing_channel.h

#include "mx5rw/capturing_channel.h"

#include <cstdio>
#include <ctime>
#include <fstream>
#include "core/paths.h"

namespace canmatik::mx5studio
{

CapturingChannel::CapturingChannel(IChannel& inner) : inner_(inner)
{
}

void CapturingChannel::open(uint32_t bitrate, BusProtocol protocol)
{
    inner_.open(bitrate, protocol);
}

void CapturingChannel::close()
{
    inner_.close();
}

void CapturingChannel::setFilter(uint32_t mask, uint32_t pattern)
{
    inner_.setFilter(mask, pattern);
}

void CapturingChannel::clearFilters()
{
    inner_.clearFilters();
}

bool CapturingChannel::isOpen() const
{
    return inner_.isOpen();
}

void CapturingChannel::record(bool tx, const CanFrame& frame)
{
    const auto now = std::chrono::steady_clock::now();
    if (!started_)
    {
        start_ = now;
        started_ = true;
    }
    Record r;
    r.t_s = std::chrono::duration<double>(now - start_).count();
    r.tx = tx;
    r.frame = frame;
    records_.push_back(std::move(r));
}

void CapturingChannel::write(const CanFrame& frame)
{
    // Record before delegating: even if the write throws, the attempt is on
    // record — which is precisely what you want when a write is what failed.
    record(true, frame);
    inner_.write(frame);
}

std::vector<CanFrame> CapturingChannel::read(uint32_t timeout_ms)
{
    std::vector<CanFrame> frames = inner_.read(timeout_ms);
    for (const CanFrame& f : frames)
    {
        record(false, f);
    }
    return frames;
}

namespace
{
// Build a marker frame from a PDU: the id plus its leading bytes, dlc-clamped.
// It is not a real bus frame — the adapter segmented the PDU itself — but it
// keeps the .asc trace anchored to the conversation.
CanFrame pdu_marker(uint32_t id, const std::vector<uint8_t>& pdu)
{
    CanFrame f{};
    f.arbitration_id = id;
    f.type = FrameType::Standard;
    f.dlc = static_cast<uint8_t>(pdu.size() > 8 ? 8 : pdu.size());
    for (uint8_t i = 0; i < f.dlc; ++i)
    {
        f.data[i] = pdu[i];
    }
    return f;
}
} // namespace

Result<void> CapturingChannel::sendHwIsoTp(uint32_t tx_id, uint32_t rx_id,
                                           const std::vector<uint8_t>& pdu)
{
    record(true, pdu_marker(tx_id, pdu));
    return inner_.sendHwIsoTp(tx_id, rx_id, pdu);
}

Result<std::vector<uint8_t>> CapturingChannel::recvHwIsoTp(uint32_t timeout_ms)
{
    auto r = inner_.recvHwIsoTp(timeout_ms);
    if (r)
    {
        record(false, pdu_marker(0, *r));
    }
    return r;
}

void CapturingChannel::clear()
{
    records_.clear();
    started_ = false;
}

Result<void> CapturingChannel::save_asc(const std::string& path) const
{
    std::ofstream f(canmatik::path_from_utf8(path), std::ios::trunc);
    if (!f)
    {
        return Result<void>::error("cannot write " + path);
    }

    // A minimal but valid Vector ASCII header. `base hex` / `timestamps
    // absolute` is what every parser keys on.
    char datebuf[64] = "unknown date";
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &now) == 0)
#else
    if (localtime_r(&now, &tm) != nullptr)
#endif
    {
        std::strftime(datebuf, sizeof(datebuf), "%a %b %d %H:%M:%S %Y", &tm);
    }
    f << "date " << datebuf << "\n";
    f << "base hex  timestamps absolute\n";
    f << "no internal events logged\n";

    char line[160];
    for (const Record& r : records_)
    {
        const CanFrame& fr = r.frame;
        const bool ext = fr.type == FrameType::Extended || fr.type == FrameType::FD;
        // Vector convention: 29-bit ids carry a trailing 'x'.
        char id[16];
        if (ext)
        {
            std::snprintf(id, sizeof(id), "%Xx", fr.arbitration_id);
        }
        else
        {
            std::snprintf(id, sizeof(id), "%X", fr.arbitration_id);
        }

        std::string bytes;
        char b[4];
        for (uint8_t i = 0; i < fr.dlc && i < 64; ++i)
        {
            std::snprintf(b, sizeof(b), "%02X ", fr.data[i]);
            bytes += b;
        }
        if (!bytes.empty())
        {
            bytes.pop_back(); // trailing space
        }

        // <time> <channel> <id> <dir> d <dlc> <bytes>
        std::snprintf(line, sizeof(line), "%11.6f %d  %-15s %s   d %d ", r.t_s, static_cast<int>(fr.channel_id) + 1, id,
                      r.tx ? "Tx" : "Rx", static_cast<int>(fr.dlc));
        f << line << bytes << "\n";
    }
    if (!f)
    {
        return Result<void>::error("failed writing " + path);
    }
    return {};
}

} // namespace canmatik::mx5studio
