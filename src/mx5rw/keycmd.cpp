// mx5rw key operations — change or reset the NC PCM's SecurityAccess key by
// patching the seed->key secret in a ROM image. Fully OFFLINE: it reads and
// writes .bin files; flashing the result is a separate `mx5rw write`.
//
// The firmware keeps the secret as data at a fixed address (RE'd, spec-018-adjacent
// work): salt at the block start, LFSR init 8 bytes in. set/reset_security_block
// patch it; the block is in the checksummed cal region, so we recompute checksums.

#include "mx5rw/commands.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "mx5/mx5_rom.h"      // correct_checksums, read_cal_id, kNcRomSize
#include "mx5/mx5_security.h" // find/set/reset_security_block

namespace
{

std::vector<uint8_t> read_file(const std::string& path, std::string& err)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
    {
        err = "cannot open " + path;
        return {};
    }
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool write_file(const std::string& path, const std::vector<uint8_t>& data)
{
    std::ofstream f(path, std::ios::binary);
    if (!f)
    {
        return false;
    }
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(f);
}

std::string hex3(const std::array<uint8_t, 3>& b)
{
    char s[7];
    std::snprintf(s, sizeof(s), "%02X%02X%02X", b[0], b[1], b[2]);
    return s;
}

// A salt printed as ASCII when it is all printable, else as hex.
std::string salt_str(const std::array<uint8_t, 5>& s)
{
    bool printable = true;
    for (uint8_t b : s)
    {
        printable = printable && (b >= 0x20 && b < 0x7F);
    }
    std::string out;
    if (printable)
    {
        out = "\"";
        for (uint8_t b : s)
        {
            out.push_back(static_cast<char>(b));
        }
        out += "\"";
    }
    else
    {
        char t[4];
        for (uint8_t b : s)
        {
            std::snprintf(t, sizeof(t), "%02X ", b);
            out += t;
        }
    }
    return out;
}

int usage()
{
    std::printf("mx5rw key — change or reset the PCM's SecurityAccess key in a ROM image (offline)\n\n"
                "  mx5rw show-key  --image <rom.bin>\n"
                "  mx5rw set-key   --image <rom.bin> [--salt STR | --salthex HH.. ] [--lfsr HHHHHH] --out <rom.bin>\n"
                "  mx5rw reset-key --image <rom.bin> --out <rom.bin>\n\n"
                "  --salt STR      up to 5 ASCII chars, e.g. EpSMZ (the MazdaEdit/Epifan salt)\n"
                "  --salthex HH..  the 5 salt bytes as hex\n"
                "  --lfsr HHHHHH   the 3-byte LFSR init in algorithm order (stock A941C5)\n"
                "  --out PATH      where to write the patched image (checksums corrected)\n\n"
                "Then flash it:  mx5rw write --image <patched.bin> --sbl <loader.bin> --write\n");
    return 2;
}

// Report the current secret. The salt tells you which key family it is — stock
// "MazdA", MazdaEdit/Epifan "EpSMZ", or a shop's custom re-lock.
void print_block(const canmatik::mx5::SecurityBlock& b)
{
    std::printf("  security block @ 0x%05zX  %s\n", b.offset, b.is_stock ? "(STOCK)" : "(custom / re-locked)");
    std::printf("  salt  : %s\n", salt_str(b.salt).c_str());
    std::printf("  lfsr  : %s (algorithm order)\n", hex3(b.lfsr).c_str());
}

bool parse_hexbytes(const std::string& h, std::vector<uint8_t>& out)
{
    if (h.size() % 2 != 0)
    {
        return false;
    }
    out.clear();
    for (std::size_t i = 0; i + 1 < h.size(); i += 2)
    {
        out.push_back(static_cast<uint8_t>(std::strtoul(h.substr(i, 2).c_str(), nullptr, 16)));
    }
    return true;
}

} // namespace

int cmd_key(int argc, char** argv)
{
    if (argc < 2)
    {
        return usage();
    }
    const std::string op = argv[1]; // set-key | reset-key | show-key
    std::string image_path, out_path, salt_str_arg, salt_hex, lfsr_hex;
    for (int i = 2; i < argc; ++i)
    {
        const std::string a = argv[i];
        const auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--image")
            image_path = next();
        else if (a == "--out")
            out_path = next();
        else if (a == "--salt")
            salt_str_arg = next();
        else if (a == "--salthex")
            salt_hex = next();
        else if (a == "--lfsr")
            lfsr_hex = next();
        else if (a == "--help" || a == "-h")
            return usage();
    }
    if (image_path.empty())
    {
        std::printf("error: --image is required\n\n");
        return usage();
    }

    std::string err;
    std::vector<uint8_t> rom = read_file(image_path, err);
    if (!err.empty())
    {
        std::printf("error: %s\n", err.c_str());
        return 1;
    }
    if (rom.size() != canmatik::mx5::kNcRomSize)
    {
        std::printf("error: %s is %zu bytes, expected %zu (a 1 MB NC ROM)\n", image_path.c_str(), rom.size(),
                    static_cast<std::size_t>(canmatik::mx5::kNcRomSize));
        return 1;
    }
    const auto cur = canmatik::mx5::find_security_block(rom);
    if (!cur)
    {
        std::printf("error: no SecurityAccess secret block found in %s (not an NC image, or an unknown layout)\n",
                    image_path.c_str());
        return 1;
    }

    const std::string cal = canmatik::mx5::read_cal_id(rom);
    std::printf("image: %s   cal-id %s\n", image_path.c_str(), cal.empty() ? "(unknown)" : cal.c_str());

    if (op == "show-key")
    {
        print_block(*cur);
        return 0;
    }

    if (op != "set-key" && op != "reset-key")
    {
        return usage();
    }
    if (out_path.empty())
    {
        std::printf("error: --out is required for %s\n", op.c_str());
        return 1;
    }

    std::printf("before:\n");
    print_block(*cur);

    std::optional<canmatik::mx5::SecurityBlock> written;
    if (op == "reset-key")
    {
        written = canmatik::mx5::reset_security_block(rom);
    }
    else // set-key
    {
        // Start from the current secret; override only what the user supplied.
        std::array<uint8_t, 5> salt = cur->salt;
        std::array<uint8_t, 3> lfsr = cur->lfsr;
        if (!salt_str_arg.empty())
        {
            if (salt_str_arg.size() > 5)
            {
                std::printf("error: --salt is at most 5 characters\n");
                return 1;
            }
            salt.fill(0xFF);
            for (std::size_t i = 0; i < salt_str_arg.size(); ++i)
            {
                salt[i] = static_cast<uint8_t>(salt_str_arg[i]);
            }
        }
        else if (!salt_hex.empty())
        {
            std::vector<uint8_t> b;
            if (!parse_hexbytes(salt_hex, b) || b.size() != 5)
            {
                std::printf("error: --salthex needs exactly 5 bytes (10 hex digits)\n");
                return 1;
            }
            std::copy(b.begin(), b.end(), salt.begin());
        }
        if (!lfsr_hex.empty())
        {
            std::vector<uint8_t> b;
            if (!parse_hexbytes(lfsr_hex, b) || b.size() != 3)
            {
                std::printf("error: --lfsr needs exactly 3 bytes (6 hex digits)\n");
                return 1;
            }
            lfsr = {b[0], b[1], b[2]};
        }
        if (salt_str_arg.empty() && salt_hex.empty() && lfsr_hex.empty())
        {
            std::printf("error: set-key needs at least one of --salt / --salthex / --lfsr\n");
            return 1;
        }
        written = canmatik::mx5::set_security_block(rom, salt, lfsr);
    }
    if (!written)
    {
        std::printf("error: failed to write the security block\n");
        return 1;
    }

    // The block is in the checksummed cal region — correct the checksums or the
    // ECU rejects the image at boot.
    const std::size_t fixed = canmatik::mx5::correct_checksums(rom);

    std::printf("after:\n");
    print_block(*written);
    std::printf("checksums: %zu corrected\n", fixed);

    if (!write_file(out_path, rom))
    {
        std::printf("error: cannot write %s\n", out_path.c_str());
        return 1;
    }
    std::printf("wrote %s. Flash it with:  mx5rw write --image %s --sbl <loader.bin> --write\n", out_path.c_str(),
                out_path.c_str());
    return 0;
}
