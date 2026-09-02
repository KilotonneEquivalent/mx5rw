/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

#include <cstdio>
#include <cstring>
#include <string>

#include "mx5rw/cli_log.h"
#include "mx5rw/commands.h"

namespace
{

int print_usage()
{
    std::printf("mx5rw — Mazda NC read/write CLI (own-ECU access). One tool, the full cycle.\n\n"
                "  mx5rw read [outfile] [options]     connect, unlock, and download the ROM\n"
                "  mx5rw write --image R ...          flash a ROM start to end (also --diff for a differential flash)\n"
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

    if (cmd == "read" || cmd == "write")
    {
        bool help = false;
        for (int i = 2; i < argc; ++i)
        {
            help = help || std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0;
        }
        const std::string log_path = help ? std::string() : cli_log_open(cmd, argc, argv);
        if (!log_path.empty())
        {
            say("session log: %s\n", log_path.c_str());
        }
        const int rc = cmd == "read" ? cmd_read(argc - 1, argv + 1) : cmd_write(argc - 1, argv + 1);
        cli_log_close(rc);
        return rc;
    }

    if (cmd == "set-key" || cmd == "reset-key" || cmd == "show-key")
    {
        return cmd_key(argc, argv);
    }

    std::printf("unknown command '%s'\n\n", cmd.c_str());
    return print_usage();
}
