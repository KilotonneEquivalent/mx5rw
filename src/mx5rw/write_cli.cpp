// mx5write — BENCH write harness for the Mazda NC (Denso SH7058) SBL flash path.
//
// **DESTRUCTIVE.** Drives a full calibration-region write (0x2000..end) on an NC
// PCM by uploading an INJECTED loader — the stock Denso SBL, passed as a file, so
// the first bench test validates our host sequence against a known-good loader —
// and streaming the image, exactly as romdrop/nc-flash do. This is the Phase-0/1
// bench-validation entry point for the write path; the GUI has no write trigger.
//
// The injected loader is a runtime file the operator points at. Denso's bytes are
// NEVER embedded, committed, or shipped with this tool (docs/mx5-fztat-api.md §8).
//
// SAFETY: a failed write mid-erase BRICKS the ECU. Run ONLY on a bench/sacrificial
// PCM with a known-good recovery (romdrop over the bench header) staged. A real
// write requires the explicit --write flag; pre-flight refuses a running
// engine, a battery under 11 V, or a calibration-id mismatch.

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "mx5/mx5_rom.h"
#include "mx5rw/progress.h"
#include "mx5rw/session.h"
#include "mx5/mx5_sdk.h" // cansdk bridge (IDeviceProvider); self-contained, no CANmatik glue

#ifdef _WIN32
#if defined(_WIN64) || defined(__x86_64__)
#include "platform/win32/bridged_j2534.h"
#else
#include "platform/win32/j2534_provider.h"
#endif
#endif

using canmatik::mx5studio::Mx5Session;
using canmatik::mx5studio::Progress;
using canmatik::mx5studio::Severity;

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

std::unique_ptr<canmatik::IDeviceProvider> make_provider(std::string& note)
{
#ifdef _WIN32
#if defined(_WIN64) || defined(__x86_64__)
    const std::string host = canmatik::find_j2534_host();
    if (host.empty())
    {
        note = "J2534 bridge unavailable: canmatik-j2534-host32.exe not found (build the 32-bit tree or place it "
               "beside this exe). Or run the 32-bit mx5write, which loads the DLL in-process.";
        return nullptr;
    }
    note = "J2534 (bridged through " + host + ")";
    return std::make_unique<canmatik::BridgedJ2534Provider>(host);
#else
    note = "J2534 (in-process)";
    return std::make_unique<canmatik::J2534Provider>();
#endif
#else
    note = "no vehicle transport on this platform";
    return nullptr;
#endif
}

int usage()
{
    std::printf(
        "mx5write — BENCH write harness (DESTRUCTIVE). Full NC SBL flash with an injected loader.\n\n"
        "  mx5write --image <rom.bin> --sbl <loader.bin> [options] --write\n\n"
        "  --image PATH          the 1 MB ROM to flash (checksums auto-corrected unless --no-checksum-fix)\n"
        "  --sbl PATH            the loader to upload — the stock Denso blob for a first bench test\n"
        "  --device N|NAME       adapter index or name (default: first found)\n"
        "  --reset               send 11 01 after a successful write. Redundant with our loader (it\n"
        "                        reboots itself); for an injected loader that halts instead\n"
        "  --allow-cal-mismatch  proceed even if the ECU's calibration id differs from the image's\n"
        "  --no-checksum-fix     do NOT auto-correct checksums (the image must already be valid)\n"
        "  --diff PATH           the ROM currently in the ECU: flash only the erase blocks that\n"
        "                        differ from it (faster, less wear). Our loader only.\n"
        "  --probe [ADDR[:LEN]]  SAFE TEST. Program a pattern into flash that is already erased and\n"
        "                        outside every checksum range — NO ERASE, so the calibration is never\n"
        "                        at risk. Exercises session/security/34/loader/36/37. Omit ADDR to\n"
        "                        pick the largest safe span. Our loader only. Read the ROM back to\n"
        "                        confirm. NOTE: programming only clears 1->0, so the span cannot be\n"
        "                        restored to 0xFF without erasing its whole block.\n"
        "  --verify-probe PATH   check a ROM read back AFTER a probe: does the span hold the pattern?\n"
        "                        Offline, touches no ECU. Uses the same span --probe would pick from\n"
        "                        --image, or the one --probe names explicitly.\n"
        "  --erase [ADDR]        DESTRUCTIVE erase-path test: erase ONE flash block (default the top,\n"
        "                        0xE0000) and stop — no program. Every NC erase block overlaps a\n"
        "                        checksum, so this leaves it invalid until re-flashed; bench only,\n"
        "                        recovery staged. Read back to see 0xFF, then restore with --diff.\n"
        "  --write               REQUIRED to actually write. Acknowledges: bench/sacrificial PCM,\n"
        "                        recovery (romdrop over the bench header) staged.\n\n"
        "A failed write mid-erase BRICKS the ECU. Bench only. Without --write this runs every\n"
        "pre-flight check and stops before writing.\n");
    return 2;
}

} // namespace

// The write/probe/erase/verify entry point, callable standalone (the mx5write
// exe) or as the `write` subcommand of the unified mx5rw CLI. argv is the usual
// vector; parsing starts at argv[1], so a dispatcher passes argv+1.
int cmd_write(int argc, char** argv)
{
    std::string image_path, sbl_path, device_sel, diff_path, probe_arg, verify_path, erase_arg;
    bool confirm = false, reset = false, allow_cal = false, fix_checksums = true, probe_requested = false;
    bool erase_requested = false;
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--image")
            image_path = next();
        else if (a == "--sbl")
            sbl_path = next();
        else if (a == "--device")
            device_sel = next();
        else if (a == "--reset")
            reset = true;
        else if (a == "--allow-cal-mismatch")
            allow_cal = true;
        else if (a == "--no-checksum-fix")
            fix_checksums = false;
        else if (a == "--diff")
            diff_path = next();
        else if (a == "--probe")
        {
            // The value is OPTIONAL. Consume it only if it looks like one: a bare
            // --probe must mean "pick a span for me", never silently fall through
            // to the full destructive write this flag exists to avoid.
            probe_requested = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                probe_arg = next();
            }
        }
        else if (a == "--erase")
        {
            // Optional block address; a bare --erase means the top block.
            erase_requested = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                erase_arg = next();
            }
        }
        else if (a == "--verify-probe")
            verify_path = next();
        else if (a == "--write")
            confirm = true;
        else if (a == "--help" || a == "-h")
            return usage();
        else
        {
            std::printf("unknown argument '%s'\n\n", a.c_str());
            return usage();
        }
    }
    // Verification is offline: it needs the reference image to locate the span,
    // but no loader and no adapter.
    if (image_path.empty() || (sbl_path.empty() && verify_path.empty()))
    {
        return usage();
    }

    // --- Load image + loader (before any ECU contact) ---
    std::string err;
    std::vector<uint8_t> image = read_file(image_path, err);
    if (!err.empty())
    {
        std::printf("error: %s\n", err.c_str());
        return 1;
    }
    if (image.size() != canmatik::mx5::kNcRomSize)
    {
        std::printf("error: image is %zu bytes, expected %zu (a 1 MB NC ROM)\n", image.size(),
                    canmatik::mx5::kNcRomSize);
        return 1;
    }
    std::vector<uint8_t> sbl;
    if (!sbl_path.empty())
    {
        sbl = read_file(sbl_path, err);
        if (!err.empty())
        {
            std::printf("error: %s\n", err.c_str());
            return 1;
        }
        if (sbl.empty())
        {
            std::printf("error: loader %s is empty\n", sbl_path.c_str());
            return 1;
        }
    }

    // --- Checksum-correct on the host, then verify zero residual (nc-flash parity) ---
    if (fix_checksums)
    {
        const std::size_t n = canmatik::mx5::correct_checksums(image);
        std::vector<uint8_t> verify = image;
        if (canmatik::mx5::correct_checksums(verify) != 0)
        {
            std::printf("error: checksums still invalid after correction — refusing to flash\n");
            return 1;
        }
        std::printf("checksums: %zu corrected, image now valid\n", n);
    }
    const std::string image_cal = canmatik::mx5::read_cal_id(image);
    if (sbl.empty())
    {
        std::printf("image cal-id: %s\n", image_cal.empty() ? "(unknown)" : image_cal.c_str());
    }
    else
    {
        std::printf("image cal-id: %s    loader: %zu bytes (injected at runtime, never embedded)\n",
                    image_cal.empty() ? "(unknown)" : image_cal.c_str(), sbl.size());
    }

    // --- Verify a read-back (offline; no ECU, no loader) --------------------
    // Resolve the span exactly as --probe would, so the two agree by construction
    // rather than by the operator remembering the address.
    if (!verify_path.empty())
    {
        uint32_t addr = 0, len = 0;
        if (!probe_arg.empty() && probe_arg != "auto")
        {
            const auto colon = probe_arg.find(':');
            addr = static_cast<uint32_t>(std::strtoul(probe_arg.substr(0, colon).c_str(), nullptr, 0));
            len = colon == std::string::npos
                      ? 256u
                      : static_cast<uint32_t>(std::strtoul(probe_arg.substr(colon + 1).c_str(), nullptr, 0));
        }
        const canmatik::mx5::ProbeTarget t =
            addr ? canmatik::mx5::ProbeTarget{addr, len, {}} : canmatik::mx5::find_probe_target(image, 256);
        if (!t.safe())
        {
            std::printf("verify: cannot locate the probe span in %s — %s\n", image_path.c_str(), t.reason.c_str());
            return 1;
        }
        std::string verr;
        const std::vector<uint8_t> back = read_file(verify_path, verr);
        if (!verr.empty())
        {
            std::printf("%s\n", verr.c_str());
            return 1;
        }
        const canmatik::mx5::ProbeVerdict v = canmatik::mx5::verify_probe(back, t.address, t.length);
        std::printf("verify 0x%05X + %u bytes against %s:\n  %s\n", t.address, t.length, verify_path.c_str(),
                    v.summary.c_str());
        if (!v.ok && v.still_erased)
        {
            std::printf("  The span is untouched, so the write never reached the flash. Check that the probe\n"
                        "  actually ran (a dry run without --write writes nothing) and that this\n"
                        "  read-back is from AFTER it.\n");
        }
        return v.ok ? 0 : 1;
    }

    // --- Differential flash (optional) -------------------------------------
    // Only the erase blocks at or above the first difference get rewritten. The
    // baseline must be what is actually IN the ECU: diffing against the wrong
    // image leaves stale blocks below the start that we then never rewrite.
    uint32_t diff_start = canmatik::mx5::kMinFlashStart;
    if (!diff_path.empty())
    {
        std::string derr;
        const std::vector<uint8_t> current = read_file(diff_path, derr);
        if (!derr.empty())
        {
            std::printf("%s\n", derr.c_str());
            return 1;
        }
        if (current.size() != image.size())
        {
            std::printf("--diff %s is %zu bytes, expected %zu — refusing to guess\n", diff_path.c_str(),
                        current.size(), image.size());
            return 1;
        }
        if (current == image)
        {
            std::printf("--diff: the image is identical to what is in the ECU — nothing to write\n");
            return 0;
        }
        diff_start = canmatik::mx5::sbl_start_for(current, image);
        const std::size_t saved = diff_start - canmatik::mx5::kMinFlashStart;
        std::printf("differential: flashing 0x%05X..end (%zu of %zu bytes; %zu KB left untouched)\n",
                    static_cast<unsigned>(diff_start), image.size() - diff_start,
                    image.size() - canmatik::mx5::kMinFlashStart, saved / 1024);
        if (diff_start == canmatik::mx5::kMinFlashStart)
        {
            std::printf("  (the first difference is below the first erase block, so this is a full write)\n");
        }
    }

    // --- Probe plan (optional) ---------------------------------------------
    // A probe programs a span that is already 0xFF and outside every checksum
    // range, so nothing has to be erased and nothing the ECU reads changes. That
    // makes it the right FIRST test: it proves the whole chain works without ever
    // opening a brick window.
    const bool probing = probe_requested;
    canmatik::mx5::ProbeTarget probe_target;
    std::vector<uint8_t> probe_data;
    if (probing)
    {
        uint32_t addr = 0, len = 0;
        if (!probe_arg.empty() && probe_arg != "auto")
        {
            const auto colon = probe_arg.find(':');
            addr = static_cast<uint32_t>(std::strtoul(probe_arg.substr(0, colon).c_str(), nullptr, 0));
            len = colon == std::string::npos
                      ? 256u
                      : static_cast<uint32_t>(std::strtoul(probe_arg.substr(colon + 1).c_str(), nullptr, 0));
        }
        probe_target = addr ? canmatik::mx5::check_probe_target(image, addr, len)
                            : canmatik::mx5::find_probe_target(image, 256);
        if (!probe_target.safe())
        {
            std::printf("probe: refused — %s\n", probe_target.reason.c_str());
            return 1;
        }
        // Shared with --verify-probe, so the two can never disagree about what
        // was supposed to be written.
        probe_data = canmatik::mx5::probe_pattern(probe_target.length);
        std::printf("probe: 0x%05X + %u bytes — erased and unchecksummed, NO ERASE will be performed\n",
                    probe_target.address, probe_target.length);
        std::printf("       after the write, read the ROM back and check that span holds the pattern\n");
    }

    // --- Erase-path test (optional, DESTRUCTIVE) ---------------------------
    // Erase one block and stop, so a read-back shows it as 0xFF. Only the TOP
    // block erases in isolation (the loader erases every base at or above the
    // start), and every NC erase block overlaps a checksum, so this is bench-only
    // and needs a re-flash to restore.
    const bool erasing = erase_requested;
    uint32_t erase_target = 0;
    if (erasing)
    {
        const auto& bases = canmatik::mx5::sbl_erase_bases();
        erase_target = bases.back(); // default: the top block
        if (!erase_arg.empty())
        {
            erase_target = static_cast<uint32_t>(std::strtoul(erase_arg.c_str(), nullptr, 0));
        }
        std::printf("erase: block 0x%05X — DESTRUCTIVE, wipes it to 0xFF; its checksums are invalid until\n"
                    "       re-flashed. Read the ROM back to confirm 0xFF, then restore with --diff.\n",
                    erase_target);
    }
    if (probing && erasing)
    {
        std::printf("error: --probe and --erase are mutually exclusive\n");
        return 1;
    }

    // --- Provider + session ---
    std::string note;
    auto provider = make_provider(note);
    std::printf("backend: %s\n", note.c_str());
    if (!provider)
    {
        return 1;
    }

    Mx5Session ecu;
    ecu.set_log([](Severity, const std::string& m) { std::printf("  %s\n", m.c_str()); });
    ecu.set_provider(provider.get());
    ecu.set_trace_dir("."); // flash-sbl-<stamp>.asc beside the working directory

    auto found = ecu.devices();
    if (!found)
    {
        std::printf("adapter scan failed: %s\n", found.error().c_str());
        return 1;
    }
    if (found->empty())
    {
        std::printf("no J2534 adapter found — plug one in and install its driver\n");
        return 1;
    }
    std::printf("adapters:\n");
    for (std::size_t i = 0; i < found->size(); ++i)
    {
        std::printf("  [%zu] %s\n", i, (*found)[i].name.c_str());
    }

    int idx = 0;
    if (!device_sel.empty())
    {
        bool numeric = true;
        for (char c : device_sel)
        {
            if (!std::isdigit(static_cast<unsigned char>(c)))
            {
                numeric = false;
                break;
            }
        }
        if (numeric)
        {
            idx = std::stoi(device_sel);
        }
        else
        {
            idx = -1;
            for (std::size_t i = 0; i < found->size(); ++i)
            {
                if ((*found)[i].name == device_sel)
                {
                    idx = static_cast<int>(i);
                    break;
                }
            }
        }
    }
    if (idx < 0 || idx >= static_cast<int>(found->size()))
    {
        std::printf("adapter '%s' not found\n", device_sel.c_str());
        return 1;
    }
    const auto device = (*found)[static_cast<std::size_t>(idx)];
    std::printf("connecting: %s\n", device.name.c_str());
    if (auto c = ecu.connect(device); !c)
    {
        std::printf("connect failed: %s\n", c.error().c_str());
        return 1;
    }

    // --- Pre-flight gates (read BEFORE the programming session) ---
    bool gate_ok = true;
    if (auto rpm = ecu.engine_rpm(); rpm)
    {
        std::printf("engine rpm: %d\n", *rpm);
        if (*rpm > 200)
        {
            std::printf("REFUSED: the engine is running — ignition ON, engine OFF for a flash\n");
            gate_ok = false;
        }
    }
    else
    {
        std::printf("engine rpm: unreadable (%s) — not blocking, but confirm the engine is off\n", rpm.error().c_str());
    }
    if (auto v = ecu.battery_voltage(); v)
    {
        std::printf("battery: %.2f V\n", *v);
        if (*v < 11.0)
        {
            std::printf("REFUSED: battery %.2f V < 11.0 V — a brown-out mid-erase bricks the ECU; charge it\n", *v);
            gate_ok = false;
        }
    }
    else
    {
        std::printf("battery: unreadable (%s) — not blocking, but confirm it is on a charger\n", v.error().c_str());
    }
    if (const std::string ecu_cal = ecu.ecu_cal_id(); !ecu_cal.empty() && !image_cal.empty())
    {
        std::printf("ECU cal-id: %s\n", ecu_cal.c_str());
        const bool match =
            ecu_cal.find(image_cal) != std::string::npos || image_cal.find(ecu_cal) != std::string::npos;
        if (!match)
        {
            std::printf("%s: ECU cal-id \"%s\" != image cal-id \"%s\" (a wrong-calibration write can brick)\n",
                        allow_cal ? "WARNING (overridden by --allow-cal-mismatch)" : "REFUSED", ecu_cal.c_str(),
                        image_cal.c_str());
            if (!allow_cal)
            {
                gate_ok = false;
            }
        }
    }
    if (!gate_ok)
    {
        std::printf("\nPre-flight gate(s) failed. Fix the above and retry.\n");
        return 1;
    }
    std::printf("pre-flight: OK\n");

    // --- Final confirmation gate ---
    if (!confirm)
    {
        if (probing)
        {
            std::printf("\n*** PROBE: programs 0x%05X + %u bytes of ALREADY-ERASED flash. No erase, no\n"
                        "checksum change, nothing the ECU reads is touched. ***\n"
                        "Pre-flight passed. Re-run with --write to actually write.\n",
                        probe_target.address, probe_target.length);
        }
        else if (erasing)
        {
            std::printf("\n*** DESTRUCTIVE: ERASES block 0x%05X to 0xFF and STOPS. Its checksums become\n"
                        "invalid until you re-flash it. BENCH/sacrificial PCM, romdrop recovery staged. ***\n"
                        "Pre-flight passed. Re-run with --write to actually erase.\n",
                        erase_target);
        }
        else
        {
            std::printf("\n*** DESTRUCTIVE: this ERASES and REPROGRAMS the PCM (0x2000..end). ***\n"
                        "Only run on a BENCH/sacrificial PCM with romdrop recovery staged.\n"
                        "Pre-flight passed. Re-run with --write to actually write.\n");
        }
        return 2;
    }

    // --- Write ---
    std::printf(probing ? "\n=== PROBE WRITE (no erase) — do not interrupt power or the bus ===\n"
                        : "\n=== WRITING via injected loader — DO NOT interrupt power or the bus ===\n");
    int last = -1;
    const auto on_progress = [&](const Progress& p) -> bool
    {
        if (p.total)
        {
            const int pct = static_cast<int>(static_cast<uint64_t>(p.done) * 100 / p.total);
            if (pct != last)
            {
                last = pct;
                std::printf("\r  %s: %3d%%  (%zu/%zu)", p.stage.c_str(), pct, p.done, p.total);
                std::fflush(stdout);
            }
        }
        return true;
    };
    if (erasing)
    {
        std::printf("\n=== ERASE block 0x%05X (no program) — do not interrupt power or the bus ===\n", erase_target);
        auto er = ecu.erase_block(image, sbl, erase_target, on_progress);
        std::printf("\n");
        if (!er.capture_path.empty())
        {
            std::printf("CAN trace: %s\n", er.capture_path.c_str());
        }
        if (er.ok)
        {
            std::printf("\n*** ERASE ACCEPTED *** (block 0x%05X wiped to 0xFF)\n", erase_target);
            std::printf("Verify:  cycle the ignition → mx5read → the block should read 0xFF\n"
                        "Restore: mx5write --image <good>.bin --sbl %s --diff <that-readback>.bin --write\n",
                        sbl_path.c_str());
            return 0;
        }
        std::printf("\n*** ERASE FAILED at %s: %s ***\n", canmatik::mx5::stage_name(er.reached), er.error.c_str());
        if (er.ecu_may_be_partial)
        {
            std::printf("The erase had begun — the block may be partly wiped. Re-flash it before driving.\n");
        }
        else
        {
            std::printf("The failure was before any erase; the ECU is as it was.\n");
        }
        return 1;
    }
    if (probing)
    {
        auto probe_report = ecu.probe_program(image, sbl, probe_target.address, probe_data, on_progress);
        std::printf("\n");
        if (!probe_report.capture_path.empty())
        {
            std::printf("CAN trace: %s\n", probe_report.capture_path.c_str());
        }
        if (probe_report.ok)
        {
            std::printf("\n*** PROBE ACCEPTED *** (%zu bytes programmed at 0x%05X, nothing erased)\n",
                        probe_report.length, probe_target.address);
            std::printf("Verify:  mx5read  → save the ROM → check 0x%05X holds the pattern\n"
                        "         (byte i = (i*7 + 0x5A) & 0xFF)\n",
                        probe_target.address);
            return 0;
        }
        std::printf("\n*** PROBE FAILED at %s: %s ***\n", canmatik::mx5::stage_name(probe_report.reached),
                    probe_report.error.c_str());
        // Our loader reports WHICH step broke through the NRC of the negative
        // response to the final loader block (GitHub #25). Translate it here, so
        // the failure explains itself instead of needing the firmware source.
        struct Why
        {
            const char* nrc;
            const char* what;
        };
        static const Why kWhy[] = {
            {"0x71", "the F-ZTAT PROGRAM routine did not download (DPFR non-zero after the SCO pulse).\n"
                     "  The on-chip transfer itself failed - suspect FTDAR/FPCS or the FKEY window."},
            {"0x72", "the F-ZTAT PROGRAM routine downloaded but refused its init at base+0x20.\n"
                     "  The routine is there and rejected the parameters - suspect FPEFEQ or the R5 callback."},
            {"0x73", "the F-ZTAT ERASE routine did not download (DPFR non-zero after the SCO pulse).\n"
                     "  Program downloaded fine, so the sequence works and only the erase slot failed."},
            {"0x74", "the F-ZTAT ERASE routine downloaded but refused its init at base+0x20."},
            {"0x75", "our loader rejected the start parameter it was patched with."},
            {"0x61", "FTDAR still had its transfer-destination ERROR flag set, so the chip refused the\n"
                     "  download outright. Not our sequence - the controller was already unhappy."},
            {"0x62", "the DPFR seed did not stick: 0xFFFF0000 is not behaving as writable RAM.\n"
                     "  A memory-map problem, not a flash-protocol one."},
        };
        for (const Why& w : kWhy)
        {
            if (probe_report.error.find(w.nrc) != std::string::npos)
            {
                std::printf("\nThe loader says: %s\n", w.what);
                break;
            }
        }
        std::printf("\nNothing was erased, so the ECU is as it was.\n");
        return 1;
    }
    auto report = ecu.write_rom_via_sbl(
        image,
        [&](const Progress& p) -> bool
        {
            if (p.total)
            {
                const int pct = static_cast<int>(static_cast<uint64_t>(p.done) * 100 / p.total);
                if (pct != last)
                {
                    last = pct;
                    std::printf("\r  %s: %3d%%  (%zu/%zu)", p.stage.c_str(), pct, p.done, p.total);
                    std::fflush(stdout);
                }
            }
            return true;
        },
        sbl, diff_start);
    std::printf("\n");
    if (!report.capture_path.empty())
    {
        std::printf("CAN trace: %s\n", report.capture_path.c_str());
    }

    if (report.ok)
    {
        std::printf("\n*** WRITE ACCEPTED *** (%zu bytes streamed)\n", report.length);
        if (reset)
        {
            std::printf("sending 11 01 reset to reboot into the new firmware...\n");
            (void)ecu.ecu_reset();
        }
        if (report.needs_power_cycle)
        {
            std::printf("NOT verified in-session (the loader has no read service). Our loader reboots the ECU\n"
                        "itself, but it comes up in the bootloader — cycle the ignition, then read the ROM\n"
                        "back and byte-compare against %s.\n",
                        image_path.c_str());
        }
        std::printf("Verify:  mx5read  → save the ROM → compare to %s\n", image_path.c_str());
        return 0;
    }
    if (report.ecu_may_be_partial)
    {
        std::printf("\n*** WRITE FAILED WITH THE FLASH PARTIALLY WRITTEN ***\n%s\n"
                    "Do NOT power the module normally — reflash/recover (romdrop) before anything else.\n",
                    report.error.c_str());
        return 4;
    }
    std::printf("\nWrite failed before any erase (recoverable, nothing changed on the ECU): %s\n", report.error.c_str());
    return 1;
}
