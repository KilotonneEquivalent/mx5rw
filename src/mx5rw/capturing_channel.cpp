/// @file capturing_channel.cpp
/// @see capturing_channel.h

#include "mx5rw/capturing_channel.h"

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include "core/paths.h"

namespace canmatik::mx5studio
{

namespace
{
void write_asc_header(std::ostream& f)
{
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
}

void write_asc_record(std::ostream& f, const CapturingChannel::Record& r)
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
    char line[160];
    std::snprintf(line, sizeof(line), "%11.6f %d  %-15s %s   d %d ", r.t_s,
                  static_cast<int>(fr.channel_id) + 1, id, r.tx ? "Tx" : "Rx", static_cast<int>(fr.dlc));
    f << line << bytes << "\n";
}
} // namespace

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

    if (live_file_.is_open() && live_error_.empty())
    {
        write_asc_record(live_file_, records_.back());
        // This is deliberately synchronous. Destructive traces are small while
        // the loader is staged, and once erase/program begins durability matters
        // more than saving a disk flush between diagnostic requests.
        live_file_.flush();
        if (!live_file_)
        {
            live_error_ = "failed writing live trace " + live_path_;
        }
    }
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
    hw_rx_id_ = rx_id;
    record(true, pdu_marker(tx_id, pdu));
    return inner_.sendHwIsoTp(tx_id, rx_id, pdu);
}

Result<std::vector<uint8_t>> CapturingChannel::recvHwIsoTp(uint32_t timeout_ms)
{
    auto r = inner_.recvHwIsoTp(timeout_ms);
    if (r)
    {
        record(false, pdu_marker(hw_rx_id_, *r));
    }
    return r;
}

void CapturingChannel::clear()
{
    records_.clear();
    started_ = false;
}

Result<void> CapturingChannel::start_live_asc(const std::string& path)
{
    if (live_file_.is_open())
    {
        return Result<void>::error("a live CAN trace is already open at " + live_path_);
    }

    const std::filesystem::path native_path = canmatik::path_from_utf8(path);
    std::error_code ec;
    if (std::filesystem::exists(native_path, ec))
    {
        return Result<void>::error("refusing to overwrite existing CAN trace " + path);
    }

    live_path_ = path;
    live_error_.clear();
    live_file_.clear();
    live_file_.open(native_path, std::ios::out);
    if (!live_file_)
    {
        live_file_.close();
        live_path_.clear();
        return Result<void>::error("cannot write " + path);
    }

    write_asc_header(live_file_);
    for (const Record& r : records_)
    {
        write_asc_record(live_file_, r);
    }
    live_file_.flush();
    if (!live_file_)
    {
        live_file_.close();
        live_path_.clear();
        return Result<void>::error("failed writing " + path);
    }
    return {};
}

Result<void> CapturingChannel::finish_live_asc()
{
    if (live_file_.is_open())
    {
        live_file_.flush();
        if (!live_file_ && live_error_.empty())
        {
            live_error_ = "failed writing live trace " + live_path_;
        }
        live_file_.close();
    }
    if (!live_error_.empty())
    {
        return Result<void>::error(live_error_);
    }
    return {};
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
    write_asc_header(f);
    for (const Record& r : records_)
    {
        write_asc_record(f, r);
    }
    if (!f)
    {
        return Result<void>::error("failed writing " + path);
    }
    return {};
}

} // namespace canmatik::mx5studio
