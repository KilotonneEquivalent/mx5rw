/// @file mx5_model.cpp
/// @see mx5_model.h

#include "mx5/mx5_model.h"

#include "mx5/mx5_rom.h"
#include "mx5/mx5_security.h"

namespace canmatik::mx5
{

bool Mx5Model::matches_cal_id(const std::string& cal_id) const
{
    for (const std::string& p : cal_id_prefixes)
    {
        if (cal_id.size() >= p.size() && cal_id.compare(0, p.size(), p) == 0)
        {
            return true;
        }
    }
    return false;
}

const Mx5Model& nc_model()
{
    // Bundles the validated NC constants (mx5_rom.h) + the "MazdA"-salted key.
    // A unit test pins every field to those constants so this cannot drift.
    static const Mx5Model model = []
    {
        Mx5Model m;
        m.generation = Mx5Generation::NC;
        m.name = "NC";
        m.ecu = "Denso";
        m.mcu = "Renesas SH7058";

        m.rom_size = kNcRomSize;
        m.cal_id_address = kNcCalIdAddress;
        m.cal_id_length = kNcCalIdLength;
        m.crc_start = kNcCrcStart;

        m.checksum_kind = ChecksumKind::DensoSubtractive;
        m.checksum_table_begin = kNcChecksumTableBegin;
        m.checksum_table_end = kNcChecksumTableEnd;

        m.isotp = cansdk::IsoTpConfig{0x7E0, 0x7E8};
        m.programming_session = 0x85;
        m.security_level = 0x01;
        m.read_block_size = 0x400;

        m.seed_len = 3;
        m.key_len = 3;
        m.security_salt = {0x4D, 0x61, 0x7A, 0x64, 0x41}; // "MazdA"
        m.key_from_seed = [](const std::vector<uint8_t>& seed) -> std::vector<uint8_t>
        {
            const auto k = nc_seed_to_key({seed[0], seed[1], seed[2]});
            return {k[0], k[1], k[2]};
        };

        // NC cal-ids are the LF engine family ("LFH9ED", "L831ED", "LF9JED", …).
        // Refine as ND/NE prefixes are established.
        m.cal_id_prefixes = {"L"};
        return m;
    }();
    return model;
}

std::vector<const Mx5Model*> known_models()
{
    return {&nc_model()};
}

const Mx5Model* detect_model(const std::string& cal_id)
{
    for (const Mx5Model* m : known_models())
    {
        if (m->matches_cal_id(cal_id))
        {
            return m;
        }
    }
    return nullptr;
}

} // namespace canmatik::mx5
