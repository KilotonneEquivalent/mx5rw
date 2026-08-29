// mx5rw — the unified Mazda NC (Denso SH7058) read/write CLI.
//
// One tool for the full cycle on an ECU you own: read the ROM (stock or custom
// keys), change or reset the SecurityAccess key in the image, and write it back.
// Each subcommand is the former standalone tool, dispatched here.
//
//   mx5rw read [outfile] [--key SECRET] [--device N]      unlock + download the ROM
//   mx5rw write --image R --sbl L [--probe|--erase|--diff C] [--write]   flash / probe / erase
//   mx5rw show-key  --image R                             print the current key secret
//   mx5rw set-key   --image R [--salt S|--lfsr H] --out O change the key in an image
//   mx5rw reset-key --image R --out O                     restore the stock key
//
// LEGITIMATE USE: access/interoperability for an ECU you own. Writing is DESTRUCTIVE
// and bench-gated behind --write; see `mx5rw write` and docs/mx5-fztat-api.md.

#include <cstdio>
#include <cstring>
#include <string>

#include "mx5rw/commands.h"

namespace
{

int print_usage()
{
    std::printf(
        "mx5rw — Mazda NC read/write CLI (own-ECU access). One tool, the full cycle.\n\n"
        "  mx5rw read [outfile] [options]     connect, unlock, and download the ROM\n"
        "  mx5rw write --image R --sbl L ...  flash a ROM (also --probe / --erase / --diff / --verify-probe)\n"
        "  mx5rw show-key  --image R          show the SecurityAccess key secret in an image\n"
        "  mx5rw set-key   --image R ... --out O   change the key (salt/LFSR) in an image, offline\n"
        "  mx5rw reset-key --image R --out O  restore the stock key (undo a shop re-lock), offline\n\n"
        "Run any subcommand with --help for its options. read/write need the J2534 adapter;\n"
        "the key commands are offline (patch a .bin, then `mx5rw write` it).\n");
    return 2;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        return print_usage();
    }
    const std::string cmd = argv[1];
    if (cmd == "-h" || cmd == "--help" || cmd == "help")
    {
        return print_usage();
    }

    // read/write parse from argv[1]; hand them argv+1 so their first arg is the
    // subcommand name (treated as the program name), the rest their flags.
    if (cmd == "read")
    {
        return cmd_read(argc - 1, argv + 1);
    }
    if (cmd == "write")
    {
        return cmd_write(argc - 1, argv + 1);
    }
    // The key ops read the operation from argv[1], so pass the original vector.
    if (cmd == "set-key" || cmd == "reset-key" || cmd == "show-key")
    {
        return cmd_key(argc, argv);
    }

    std::printf("unknown command '%s'\n\n", cmd.c_str());
    return print_usage();
}
