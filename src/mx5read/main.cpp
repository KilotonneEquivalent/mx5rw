// mx5read — unlock a Mazda NC (Denso SH7058) PCM and read its ROM.
//
// Connects to the ECU, tries the KNOWN seed->key salts ("MazdA" stock, "EpSMZ"
// MazdaEdit/Epifan), and on the first that unlocks downloads the whole ROM with
// progress. Pass --key <SECRET> to substitute your own salt for the two known
// ones (e.g. an ECU a shop re-locked with a changed secret).
//
// LEGITIMATE USE: access/interoperability for an ECU you own. It reads only —
// it never writes the ECU.

#include <cstdio>
#include <iostream>
#include <string>

#include "attack.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // GetConsoleProcessList — detect a double-click launch to pause on exit
#endif

namespace
{

void print_usage()
{
    std::printf(
        "mx5read — unlock a Mazda NC (Denso SH7058) PCM and read its ROM (own-ECU access)\n\n"
        "  mx5read [outfile] [options]      connect, unlock, and download the ROM with progress.\n"
        "                                     Without outfile the file is auto-named.\n\n"
        "options:\n"
        "  --device N        adapter index (default: prompt / first found)\n"
        "  --key SECRET      use this salt instead of the two known ones (MazdA, EpSMZ)\n"
        "  --session HH|none session byte to enter before unlock (default 85)\n\n"
        "The read uses fixed 0x400 blocks (the NC PCM rejects larger; NRC 0x31) and takes\n"
        "~3-4 min for 1 MB — the ECU's per-block response time, not the link. This matches\n"
        "nc-flash and romdrop; a materially faster read needs an in-ECU streaming loader.\n");
}

void wait_to_read_result()
{
#ifdef _WIN32
    // Pause at the end of a double-clicked run so the result is readable before the
    // console Explorer spawned for us closes. Exactly one attached process is the
    // double-click signal; from a shell the count is higher, so scripting is
    // unaffected.
    DWORD pids[2];
    if (GetConsoleProcessList(pids, 2) == 1)
    {
        std::printf("\nPress Enter to close...");
        std::fflush(stdout);
        std::string dummy;
        std::getline(std::cin, dummy);
    }
#endif
}

} // namespace

int main(int argc, char** argv)
{
    if (argc >= 2)
    {
        const std::string a = argv[1];
        if (a == "-h" || a == "--help" || a == "help")
        {
            print_usage();
            return 0;
        }
    }
    const int rc = cmd_read(argc, argv);
    // Keep a double-clicked window open so the result is readable before it closes.
    wait_to_read_result();
    return rc;
}
