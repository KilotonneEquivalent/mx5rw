#pragma once
#include "read_cli.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "mx5/mx5_rom.h"
#include "mx5/nc_keygen.h"
#include "mx5rw/cli_log.h"

#ifdef _WIN32
#include "cansdk/channel.h"
#include "cansdk/device_info.h"
#include "cansdk/device_provider.h"
#include "cansdk/isotp.h"

#if defined(_WIN64) || defined(__x86_64__)
#include "platform/win32/bridged_j2534.h"
#else
#include "platform/win32/j2534_provider.h"
#endif

namespace
{
// Transport types live in namespace cansdk; the J2534 providers in canmatik.
using cansdk::BusProtocol;
using cansdk::DeviceInfo;
using cansdk::IChannel;
using cansdk::IDeviceProvider;

std::string hx(const std::vector<uint8_t>& b, size_t from = 0, size_t n = std::string::npos)
{
    std::string s;
    char t[4];
    const size_t end = (n == std::string::npos) ? b.size() : std::min(b.size(), from + n);
    for (size_t i = from; i < end; ++i)
    {
        std::snprintf(t, sizeof(t), "%02X ", b[i]);
        s += t;
    }
    if (!s.empty())
    {
        s.pop_back();
    }
    return s;
}

std::unique_ptr<IDeviceProvider> make_provider(std::string& note)
{
#if defined(_WIN64) || defined(__x86_64__)
    const std::string host = canmatik::find_j2534_host();
    if (host.empty())
    {
        note = "J2534 bridge unavailable: canmatik-j2534-host32.exe not found (build the 32-bit tree or put it "
               "beside this exe). Or run the 32-bit mx5rw, which loads the DLL in-process.";
        return nullptr;
    }
    note = "J2534 (bridged through " + host + ")";
    return std::make_unique<canmatik::BridgedJ2534Provider>(host);
#else
    note = "J2534 (in-process)";
    return std::make_unique<canmatik::J2534Provider>();
#endif
}

// One request/response over ISO-TP, returning the raw response payload (incl. a
// 7F negative response), or empty on transport failure.
std::vector<uint8_t> req(cansdk::IsoTpTransport& tp, const std::vector<uint8_t>& pdu, std::string& err)
{
    auto r = tp.request(pdu);
    if (!r)
    {
        err = r.error();
        return {};
    }
    return *r;
}

const char* nrc_name(uint8_t nrc)
{
    switch (nrc)
    {
    case 0x35:
        return "invalidKey";
    case 0x36:
        return "exceededNumberOfAttempts (LOCKOUT)";
    case 0x37:
        return "requiredTimeDelayNotExpired (LOCKOUT)";
    case 0x24:
        return "requestSequenceError";
    case 0x22:
        return "conditionsNotCorrect";
    case 0x31:
        return "requestOutOfRange";
    case 0x11:
        return "serviceNotSupported";
    case 0x78:
        return "responsePending";
    default:
        return "?";
    }
}

std::vector<std::string> load_words(const std::string& path)
{
    std::vector<std::string> out;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line))
    {
        const auto h = line.find('#');
        if (h != std::string::npos)
        {
            line = line.substr(0, h);
        }
        const auto a = line.find_first_not_of(" \t\r\n");
        if (a == std::string::npos)
        {
            continue;
        }
        const auto b = line.find_last_not_of(" \t\r\n");
        out.push_back(line.substr(a, b - a + 1));
    }
    return out;
}

// An opened adapter + the provider that owns it. Declaration order matters:
// `channel` is destroyed before `provider` (reverse declaration order), so the
// provider always outlives the channel it created.
struct EcuConn
{
    std::unique_ptr<IDeviceProvider> provider;
    std::unique_ptr<IChannel> channel;
    explicit operator bool() const
    {
        return channel != nullptr;
    }
};

// Enumerate adapters, pick one (interactive prompt if device_idx < 0), and open
// an ISO15765 channel. Prints progress; returns a falsy EcuConn on any failure.
EcuConn open_ecu(int device_idx)
{
    EcuConn c;
    std::string note;
    c.provider = make_provider(note);
    say("backend: %s\n", note.c_str());
    if (!c.provider)
    {
        return c;
    }
    auto devices = c.provider->enumerate();
    if (devices.empty())
    {
        say("no J2534 adapter found. Plug one in / install its driver.\n");
        return c;
    }
    say("adapters:\n");
    for (size_t i = 0; i < devices.size(); ++i)
    {
        say("  [%zu] %s\n", i, devices[i].name.c_str());
    }
    if (device_idx < 0) // interactive: ask which one
    {
        say("select adapter number [0]: ");
        say_flush();
        std::string line;
        if (std::getline(std::cin, line))
        {
            log_only("(answer: \"%s\")", line.c_str());
            const auto p = line.find_first_not_of(" \t\r\n");
            if (p == std::string::npos)
            {
                device_idx = 0;
            }
            else
            {
                try
                {
                    device_idx = std::stoi(line.substr(p));
                }
                catch (...)
                {
                    device_idx = 0;
                }
            }
        }
        else
        {
            device_idx = 0; // no stdin (EOF) = default 0
        }
    }
    if (device_idx < 0 || device_idx >= static_cast<int>(devices.size()))
    {
        say("no adapter [%d]\n", device_idx);
        return c;
    }
    try
    {
        say("connecting: %s\n", devices[static_cast<size_t>(device_idx)].name.c_str());
        c.channel = c.provider->connect(devices[static_cast<size_t>(device_idx)]);
        c.channel->open(500000, BusProtocol::ISO15765);
    }
    catch (const std::exception& e)
    {
        say("connect failed: %s\n", e.what());
        c.channel.reset();
        return c;
    }
    say("connected.\n");
    return c;
}

// TesterPresent + (optionally) the programming session. Returns false only if the
// ECU is silent to 3E 01 (nothing else on the bus to do).
bool present_and_session(cansdk::IsoTpTransport& tp, int session)
{
    std::string err;
    if (auto r = req(tp, {0x3E, 0x01}, err); r.empty())
    {
        say("tester present (3E 01): no response (%s). Is the ignition on, engine off?\n", err.c_str());
        return false;
    }
    else
    {
        say("3E 01 -> %s\n", hx(r).c_str());
    }
    if (session >= 0)
    {
        auto r = req(tp, {0x10, static_cast<uint8_t>(session)}, err);
        say("10 %02X -> %s\n", session, r.empty() ? ("(no response: " + err + ")").c_str() : hx(r).c_str());
        if (r.size() >= 1 && r[0] == 0x7F)
        {
            const uint8_t nrc = r.size() > 2 ? r[2] : 0;
            say("session refused (7F 10 %02X %s) — trying to continue anyway.\n", nrc, nrc_name(nrc));
        }
    }
    return true;
}

// Result of a single salt attempt against the ECU.
enum class Try
{
    Accepted, // 67 02 — this salt's key unlocked the ECU
    Wrong,    // 7F 27 35 (or other non-lockout) — try the next salt
    Lockout,  // 7F 27 36/37 — stop; power-cycle needed
    NoSeed,   // could not even get a seed
};

// One attempt: fresh seed (27 01), compute the key for `salt`, send it (27 02),
// print the outcome. `re_enter_session` (the 10 xx byte, or -1) is used to recover
// if the seed request fails mid-run.
Try try_salt(cansdk::IsoTpTransport& tp, const std::string& salt, const nckey::Params& base, int re_enter_session,
             const char* tag)
{
    std::string err;
    auto sr = req(tp, {0x27, 0x01}, err);
    if (sr.size() < 5 || sr[0] != 0x67)
    {
        say("%s seed request 27 01 failed: %s — re-entering session.\n", tag,
                    sr.empty() ? err.c_str() : hx(sr).c_str());
        if (re_enter_session >= 0)
        {
            req(tp, {0x10, static_cast<uint8_t>(re_enter_session)}, err);
        }
        sr = req(tp, {0x27, 0x01}, err);
        if (sr.size() < 5 || sr[0] != 0x67)
        {
            say("    still no seed.\n");
            return Try::NoSeed;
        }
    }
    const std::array<uint8_t, 3> seed{sr[2], sr[3], sr[4]};

    nckey::Params p = base;
    p.salt.assign(salt.begin(), salt.end());
    const auto key = nckey::compute_key(p, seed);

    auto kr = req(tp, {0x27, 0x02, key[0], key[1], key[2]}, err);

    char seedhex[8], keyhex[8];
    std::snprintf(seedhex, sizeof(seedhex), "%02X%02X%02X", seed[0], seed[1], seed[2]);
    std::snprintf(keyhex, sizeof(keyhex), "%02X%02X%02X", key[0], key[1], key[2]);

    if (kr.size() >= 2 && kr[0] == 0x67 && kr[1] == 0x02)
    {
        say("%s salt \"%s\"  seed %s  key %s  -> *** ACCEPTED (67 02) ***\n", tag, salt.c_str(), seedhex,
                    keyhex);
        return Try::Accepted;
    }
    if (kr.size() >= 3 && kr[0] == 0x7F && kr[1] == 0x27)
    {
        const uint8_t nrc = kr[2];
        say("%s salt \"%s\"  seed %s  key %s  -> WRONG (7F 27 %02X %s)\n", tag, salt.c_str(), seedhex, keyhex,
                    nrc, nrc_name(nrc));
        return (nrc == 0x36 || nrc == 0x37) ? Try::Lockout : Try::Wrong;
    }
    say("%s salt \"%s\"  seed %s  key %s  -> unexpected: %s\n", tag, salt.c_str(), seedhex, keyhex,
                kr.empty() ? err.c_str() : hx(kr).c_str());
    return Try::Wrong;
}

// Read the whole 1 MiB ROM (== canmatik::mx5::kNcRomSize) via 0x23 block reads on
// an already-unlocked session, showing a live percentage. Returns the image, or
// empty on failure.
//
// Fixed 0x400 blocks — the same size nc-flash and romdrop use. The NC PCM rejects
// ReadMemoryByAddress lengths above 0x400 (NRC 0x31), so there is no larger block
// to probe for. The read floor (~0.2 s/block, ~215 s for 1 MB) is per-block
// request/response latency at the ECU, not link pacing: setting the ISO-TP
// flow-control STmin/BlockSize to 0 was measured to change nothing. The only
// materially faster path is an in-ECU streaming loader (fewer round-trips).
std::vector<uint8_t> read_whole_rom(cansdk::IsoTpTransport& tp)
{
    constexpr uint32_t kRomSize = 0x100000; // NC ROM = 1 MiB
    constexpr uint16_t kBlock = 0x400;      // ECU's max ReadMemoryByAddress length

    std::string last_reply; // what the ECU said to the block that failed (diagnosis)
    auto read_block = [&](uint32_t addr, uint16_t len, std::vector<uint8_t>& data) -> bool {
        const std::vector<uint8_t> pdu = {
            0x23,
            static_cast<uint8_t>(addr >> 24),
            static_cast<uint8_t>(addr >> 16),
            static_cast<uint8_t>(addr >> 8),
            static_cast<uint8_t>(addr),
            static_cast<uint8_t>(len >> 8),
            static_cast<uint8_t>(len),
        };
        for (int attempt = 0; attempt < 30; ++attempt) // tolerate 7F 23 78 responsePending
        {
            std::string err;
            auto r = req(tp, pdu, err);
            if (r.size() >= 3 && r[0] == 0x7F && r[1] == 0x23 && r[2] == 0x78)
            {
                continue;
            }
            if (r.empty() || r[0] != 0x63)
            {
                last_reply = r.empty() ? (err.empty() ? "no reply" : err) : hx(r);
                return false;
            }
            data.assign(r.begin() + 1, r.end());
            return data.size() == len;
        }
        return false;
    };

    const uint16_t blk = kBlock;
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<uint8_t> rom;
    rom.reserve(kRomSize);
    int last_pct = -1;
    for (uint32_t addr = 0; addr < kRomSize; addr += blk)
    {
        const uint16_t n = static_cast<uint16_t>(kRomSize - addr < blk ? kRomSize - addr : blk);
        std::vector<uint8_t> data;
        // Idempotent per-block retry: a dropped block is re-requested with a short
        // growing backoff (nc-flash parity). Attempt 1 is the clean-link path.
        bool got = read_block(addr, n, data);
        for (int attempt = 1; !got && attempt < 8; ++attempt)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min(200 * attempt, 1000)));
            data.clear();
            got = read_block(addr, n, data);
        }
        if (!got)
        {
            say("\n  read failed at 0x%05X after 8 attempts — the ROM was not fully downloaded.\n", addr);
            say("  last reply to 23: %s\n", last_reply.c_str());
            if (addr == 0 && last_reply.rfind("7F 23", 0) == 0)
            {
                // Session and security were accepted but the very first block
                // read is refused: that is the boot ROM, which has no service 23.
                // The application firmware is missing (blank/partial flash) or
                // the PCM is being held in the loader. Nothing to read here.
                say("  the BOOT ROM is answering (session + security OK, ReadMemoryByAddress refused):\n"
                            "  the application firmware is not running — the flash is blank/partial. Reflash it.\n");
            }
            return {};
        }
        rom.insert(rom.end(), data.begin(), data.end());
        const int pct = static_cast<int>(static_cast<uint64_t>(rom.size()) * 100 / kRomSize);
        if (pct != last_pct)
        {
            last_pct = pct;
            say("\r  reading ROM: %3d%%  (%u / %u bytes)", pct, static_cast<unsigned>(rom.size()),
                        static_cast<unsigned>(kRomSize));
            std::fflush(stdout);
        }
    }
    say("\n");
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double kbps = secs > 0.0 ? (static_cast<double>(rom.size()) / 1024.0) / secs : 0.0;
    say("  read %zu bytes in %.1f s (%.1f KB/s)\n", rom.size(), secs, kbps);

    // A dump is not trustworthy on its own. Service 23 answers with data and
    // NOTHING else — no address echo — so a response that arrives one message
    // late is indistinguishable from the block we asked for, and on the bench
    // (2026-09-02) that happens: single 1 KB blocks come back holding the
    // PREVIOUS block's bytes. The ROM's own checksum table (0xFF650) is the
    // end-to-end check the ECU itself uses, so verify against it here and
    // re-read whatever it condemns.
    //
    // Re-reads are free of risk (reads are idempotent) but not of time, so the
    // suspects go first: inside a failing range, a block holding exactly the
    // preceding block's bytes is the stale-response signature. Only if that does
    // not settle the range is the whole range read again.
    for (int pass = 0; pass <= 2; ++pass)
    {
        const auto entries = canmatik::mx5::checksum_entries(rom);
        std::vector<canmatik::mx5::ChecksumEntry> bad;
        for (const auto& e : entries)
        {
            if (!e.ok())
            {
                bad.push_back(e);
            }
        }
        if (bad.empty())
        {
            say(pass == 0 ? "  checksum table: all %zu ranges OK — the dump is internally consistent\n"
                          : "  checksum table: all %zu ranges OK after re-reading\n",
                entries.size());
            break;
        }
        if (entries.empty())
        {
            say("  checksum table: not found at 0x%05X — dump not verified\n",
                static_cast<unsigned>(canmatik::mx5::kNcChecksumTableBegin));
            break;
        }
        if (pass == 2)
        {
            say("  checksum table: %zu range(s) still do not add up after two re-read passes.\n"
                "  Either the flash really holds these bytes (a bad write) or the ROM was never\n"
                "  checksum-corrected. Compare against the image you wrote before trusting this dump.\n",
                bad.size());
            break;
        }

        // Which blocks to fetch again.
        std::vector<uint32_t> again;
        for (const auto& e : bad)
        {
            const uint32_t first = e.start / blk * blk;
            const uint32_t last = e.end / blk * blk;
            for (uint32_t a = first; a <= last && a < kRomSize; a += blk)
            {
                const bool stale_shaped =
                    a >= blk && std::equal(rom.begin() + a, rom.begin() + a + blk, rom.begin() + a - blk);
                if (pass == 1 || stale_shaped)
                {
                    again.push_back(a);
                }
            }
        }
        if (again.empty())
        {
            continue; // nothing suspect in pass 0 — pass 1 re-reads the range wholesale
        }
        say("  %zu checksum range(s) do not add up; re-reading %zu block(s)%s\n", bad.size(), again.size(),
            pass == 0 ? " that hold the preceding block's bytes" : "");

        for (const uint32_t a : again)
        {
            std::vector<uint8_t> data;
            bool got = read_block(a, blk, data);
            for (int attempt = 1; !got && attempt < 8; ++attempt)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(std::min(200 * attempt, 1000)));
                data.clear();
                got = read_block(a, blk, data);
            }
            if (!got)
            {
                say("  re-read of 0x%05X failed: %s\n", a, last_reply.c_str());
                continue;
            }
            if (!std::equal(data.begin(), data.end(), rom.begin() + a))
            {
                say("  0x%05X: re-read differs from the first read — the first one was stale\n", a);
                std::copy(data.begin(), data.end(), rom.begin() + a);
            }
        }
    }
    return rom;
}

std::string default_outfile()
{
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[64];
    if (std::strftime(buf, sizeof(buf), "mx5-rom-%Y%m%d-%H%M%S.bin", &tm) == 0)
    {
        return "mx5-rom.bin";
    }
    return buf;
}

} // namespace

// ---------------------------------------------------------------------------
// Connect, unlock with the known salts (or the --key secret), and download the
// ROM with progress.
// ---------------------------------------------------------------------------
int cmd_read(int argc, char** argv)
{
    // args: [outfile] [--device N] [--key SECRET] [--session HH|none]
    for (int i = 1; i < argc; ++i)
    {
        if (std::string(argv[i]) == "--help" || std::string(argv[i]) == "-h")
        {
            say("usage: mx5rw read [outfile] [--device N] [--key SECRET] [--session HH|none]\n"
                "  outfile        where the ROM goes (default mx5-rom-<stamp>.bin)\n"
                "  --device N     adapter index (default: ask)\n"
                "  --key SECRET   try only this SecurityAccess salt instead of the known ones\n"
                "  --session HH   diagnostic session to enter first (default 85; 'none' skips it)\n"
                "Everything printed is also written to mx5rw-read-<stamp>.log.\n");
            return 2;
        }
    }
    std::string outfile;
    // argv[1], when present and not an option, is the output filename.
    int argstart = 1;
    if (argc >= 2 && std::string(argv[1]).rfind("--", 0) != 0)
    {
        outfile = argv[1];
        argstart = 2;
    }

    int device_idx = -1, session = 0x85;
    nckey::Params base;
    // The KNOWN NC salts, tried in order: stock first, then MazdaEdit/Epifan.
    // --key <SECRET> replaces this set with a single salt the caller supplies.
    std::vector<std::string> salts = {"MazdA", "EpSMZ"};
    for (int i = argstart; i < argc; ++i)
    {
        std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--device")
        {
            device_idx = std::stoi(next());
        }
        else if (a == "--key") // substitute the two known salts with the caller's secret
        {
            std::string k = next();
            if (!k.empty())
            {
                salts = {k};
            }
        }
        else if (a == "--session")
        {
            std::string s = next();
            session = (s == "none") ? -1 : static_cast<int>(std::stoul(s, nullptr, 16));
        }
    }

    EcuConn conn = open_ecu(device_idx);
    if (!conn)
    {
        return 1;
    }

    cansdk::IsoTpConfig cfg;
    cfg.tx_id = 0x7E0;
    cfg.rx_id = 0x7E8;
    cansdk::IsoTpTransport tp(*conn.channel, cfg);

    if (!present_and_session(tp, session))
    {
        return 1;
    }

    say("\nchecking %zu known key(s): ", salts.size());
    for (size_t i = 0; i < salts.size(); ++i)
    {
        say("\"%s\"%s", salts[i].c_str(), i + 1 < salts.size() ? ", " : "\n");
    }

    std::string unlocked_salt;
    for (size_t i = 0; i < salts.size(); ++i)
    {
        char tag[8];
        std::snprintf(tag, sizeof(tag), "[%zu]", i);
        const Try t = try_salt(tp, salts[i], base, session, tag);
        if (t == Try::Accepted)
        {
            unlocked_salt = salts[i];
            break;
        }
        if (t == Try::Lockout)
        {
            say("\nLOCKOUT — the ECU is refusing further attempts. Power-cycle it (ignition off->on),\n"
                        "then run mx5rw read again.\n");
            return 3;
        }
        if (t == Try::NoSeed)
        {
            say("\nCould not obtain a seed — aborting.\n");
            return 1;
        }
    }

    if (unlocked_salt.empty())
    {
        const bool custom = !(salts.size() == 2 && salts[0] == "MazdA" && salts[1] == "EpSMZ");
        if (custom)
        {
            say("\nThe supplied --key secret did not unlock this ECU.\n");
        }
        else
        {
            say("\nNeither known salt unlocked this ECU — its secret is neither the stock \"MazdA\" nor\n"
                        "the MazdaEdit/Epifan \"EpSMZ\". If you know the secret it was re-locked with, pass it\n"
                        "with --key SECRET.\n");
        }
        return 1;
    }

    const bool epifan = (unlocked_salt == "EpSMZ");
    say("\n*** UNLOCKED with \"%s\" (%s) ***\n", unlocked_salt.c_str(),
                epifan ? "MazdaEdit/Epifan-locked ECU" : "stock Mazda key");

    if (outfile.empty())
    {
        outfile = default_outfile();
    }
    say("downloading ROM to %s ...\n", outfile.c_str());

    std::vector<uint8_t> rom = read_whole_rom(tp);
    if (rom.empty())
    {
        return 1;
    }

    std::ofstream out(outfile, std::ios::binary);
    if (!out)
    {
        say("cannot open %s for writing.\n", outfile.c_str());
        return 1;
    }
    out.write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
    out.close();

    std::error_code ec;
    const auto abs = std::filesystem::absolute(outfile, ec);
    say("\nDone. %zu bytes saved to %s\n", rom.size(),
                ec ? outfile.c_str() : abs.string().c_str());
    say("(unlock salt: \"%s\"%s)\n", unlocked_salt.c_str(),
                epifan ? " — keep this; your ECU is MazdaEdit/Epifan-locked" : "");
    return 0;
}


#else // !_WIN32

int cmd_read(int, char**)
{
    say("reading needs a J2534 adapter and is Windows-only in this build.\n");
    return 2;
}

#endif
