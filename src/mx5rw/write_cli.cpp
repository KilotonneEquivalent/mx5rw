// mx5rw write — BENCH write harness for the Mazda NC (Denso SH7058) SBL flash path.
//
// **DESTRUCTIVE.** Drives a full calibration-region write (0x2000..end) on an NC
// PCM by uploading the clean-room loader embedded from assets/nc_sbl.bin and
// streaming the image. The CLI deliberately has no runtime loader override: the
// reviewed host and firmware artifacts stay versioned and tested as one unit.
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
#include "mx5rw/cli_log.h"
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

// Our loader answers every flash failure as `7F 36 <nrc> <4 bytes>`: the F-ZTAT
// routine's raw FPFR, for NRC 0x67 the CPU exception vector + PC, for NRC 0x68
// the flash address that did not read back. The library decodes all three
// (mx5_postmortem.h); this just picks whichever applies.
std::string explain_loader_error(const std::string& err)
{
    const std::size_t sbl_size = canmatik::mx5::embedded_sbl().size();
    std::string out = canmatik::mx5::describe_sbl_exception(err, sbl_size);
    if (out.empty())
    {
        out = canmatik::mx5::describe_sbl_verify_failure(err);
    }
    if (out.empty())
    {
        out = canmatik::mx5::describe_fztat_status(err);
    }
    return out;
}

std::unique_ptr<canmatik::IDeviceProvider> make_provider(std::string& note)
{
#ifdef _WIN32
#if defined(_WIN64) || defined(__x86_64__)
    const std::string host = canmatik::find_j2534_host();
    if (host.empty())
    {
        note = "J2534 bridge unavailable: canmatik-j2534-host32.exe not found (build the 32-bit tree or place it "
               "beside this exe). Or run the 32-bit mx5rw, which loads the DLL in-process.";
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
    say(
        "mx5rw write — BENCH write harness (DESTRUCTIVE). Uses the embedded NC SBL.\n\n"
        "  mx5rw write --image <rom.bin> [options] --write\n\n"
        "  --image PATH          the 1 MB ROM to flash (checksums auto-corrected unless --no-checksum-fix)\n"
        "  --device N|NAME       adapter index or name (default: first found)\n"
        "  --reset               send 11 01 after a successful write. Redundant with our loader (it\n"
        "                        reboots itself); retained for recovery/diagnostic use\n"
        "  --allow-cal-mismatch  proceed even if the ECU's calibration id differs from the image's\n"
        "  --no-checksum-fix     do NOT auto-correct checksums (the image must already be valid)\n"
        "  --diff PATH           the ROM currently in the ECU: flash only the erase blocks that\n"
        "                        differ from it (faster, less wear).\n"
        "  --write               REQUIRED to actually write. Acknowledges: bench/sacrificial PCM,\n"
        "                        recovery (romdrop over the bench header) staged.\n"
        "  --postmortem          do NOT write: read the black box our loader left in PCM RAM after a\n"
        "                        failed write (phase, block, exception, watchdog evidence). Run it\n"
        "                        BEFORE any power cycle — that clears the record. Touches no flash.\n\n"
        "Without --diff, this flashes the whole calibration region (0x2000..end) start to finish.\n"
        "A failed write mid-erase BRICKS the ECU. Bench only. Without --write this runs every\n"
        "pre-flight check and stops before writing.\n"
        "Everything printed is also written to mx5rw-write-<stamp>.log, beside the flash-*.asc traces.\n");
    return 2;
}

} // namespace

// The write entry point for the unified mx5rw CLI: flashes the whole calibration
// region (or, with --diff, the differential span). argv is the usual vector;
// parsing starts at argv[1], so the dispatcher passes argv+1.
int cmd_write(int argc, char** argv)
{
    std::string image_path, device_sel, diff_path;
    bool confirm = false, reset = false, allow_cal = false, fix_checksums = true, postmortem = false;
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--image")
            image_path = next();
        else if (a == "--device")
            device_sel = next();
        else if (a == "--reset")
            reset = true;
        else if (a == "--postmortem")
            postmortem = true;
        else if (a == "--allow-cal-mismatch")
            allow_cal = true;
        else if (a == "--no-checksum-fix")
            fix_checksums = false;
        else if (a == "--diff")
            diff_path = next();
        else if (a == "--write")
            confirm = true;
        else if (a == "--help" || a == "-h")
            return usage();
        else
        {
            say("unknown argument '%s'\n\n", a.c_str());
            return usage();
        }
    }
    if (image_path.empty())
    {
        return usage();
    }

    // --- Load image + embedded loader (before any ECU contact) ---
    std::string err;
    std::vector<uint8_t> image = read_file(image_path, err);
    if (!err.empty())
    {
        say("error: %s\n", err.c_str());
        return 1;
    }
    if (image.size() != canmatik::mx5::kNcRomSize)
    {
        say("error: image is %zu bytes, expected %zu (a 1 MB NC ROM)\n", image.size(),
                    canmatik::mx5::kNcRomSize);
        return 1;
    }
    // --- Checksum-correct on the host, then verify zero residual (nc-flash parity) ---
    if (fix_checksums)
    {
        // Name every entry we are about to rewrite: a STOCK read of LFH9ED carries
        // one stale entry (0xB7000-0xF3FFF, stored E2E7AA4D) that the ECU evidently
        // tolerates, so "1 corrected" on an untouched dump is expected — but the
        // bytes that reach the flash then differ from the file, and a read-back
        // compare has to know where.
        for (const auto& e : canmatik::mx5::checksum_entries(image))
        {
            if (!e.ok())
            {
                say("checksums: entry %06X-%06X stored %08X -> computed %08X\n", e.start, e.end, e.stored,
                    e.computed);
            }
        }
        const std::size_t n = canmatik::mx5::correct_checksums(image);
        std::vector<uint8_t> verify = image;
        if (canmatik::mx5::correct_checksums(verify) != 0)
        {
            say("error: checksums still invalid after correction — refusing to flash\n");
            return 1;
        }
        say("checksums: %zu corrected, image now valid\n", n);
    }
    const std::string image_cal = canmatik::mx5::read_cal_id(image);

    const std::vector<uint8_t> sbl = canmatik::mx5::embedded_sbl();
    if (sbl.empty())
    {
        say("error: the write-SBL was not embedded at build time\n");
        return 1;
    }
    say("image cal-id: %s    loader: %zu bytes (embedded clean-room SBL)\n",
                image_cal.empty() ? "(unknown)" : image_cal.c_str(), sbl.size());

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
            say("%s\n", derr.c_str());
            return 1;
        }
        if (current.size() != image.size())
        {
            say("--diff %s is %zu bytes, expected %zu — refusing to guess\n", diff_path.c_str(),
                        current.size(), image.size());
            return 1;
        }
        if (current == image)
        {
            say("--diff: the image is identical to what is in the ECU — nothing to write\n");
            return 0;
        }
        diff_start = canmatik::mx5::sbl_start_for(current, image);
        const std::size_t saved = diff_start - canmatik::mx5::kMinFlashStart;
        say("differential: flashing 0x%05X..end (%zu of %zu bytes; %zu KB left untouched)\n",
                    static_cast<unsigned>(diff_start), image.size() - diff_start,
                    image.size() - canmatik::mx5::kMinFlashStart, saved / 1024);
        if (diff_start == canmatik::mx5::kMinFlashStart)
        {
            say("  (the first difference is below the first erase block, so this is a full write)\n");
        }
    }

    // --- Provider + session ---
    std::string note;
    auto provider = make_provider(note);
    say("backend: %s\n", note.c_str());
    if (!provider)
    {
        return 1;
    }

    Mx5Session ecu;
    ecu.set_log([](Severity, const std::string& m) { say("  %s\n", m.c_str()); });
    ecu.set_provider(provider.get());
    ecu.set_trace_dir("."); // flash-sbl-<stamp>.asc beside the working directory

    auto found = ecu.devices();
    if (!found)
    {
        say("adapter scan failed: %s\n", found.error().c_str());
        return 1;
    }
    if (found->empty())
    {
        say("no J2534 adapter found — plug one in and install its driver\n");
        return 1;
    }
    say("adapters:\n");
    for (std::size_t i = 0; i < found->size(); ++i)
    {
        say("  [%zu] %s\n", i, (*found)[i].name.c_str());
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
        say("adapter '%s' not found\n", device_sel.c_str());
        return 1;
    }
    const auto device = (*found)[static_cast<std::size_t>(idx)];
    say("connecting: %s\n", device.name.c_str());
    if (auto c = ecu.connect(device); !c)
    {
        say("connect failed: %s\n", c.error().c_str());
        return 1;
    }

    // --- Post-mortem only: no gates (the application is not running to answer
    //     them), no write. Read the record and say what state the PCM is in. ---
    if (postmortem)
    {
        say("\n=== POST-MORTEM: reading the loader's black box (no flash is touched) ===\n");
        const auto pm = ecu.post_mortem(image);
        say("%s\n", canmatik::mx5::describe_post_mortem(pm, sbl.size()).c_str());
        if (!pm.capture_path.empty())
        {
            say("post-mortem CAN trace: %s\n", pm.capture_path.c_str());
        }
        return pm.ok ? 0 : 1;
    }

    // --- Pre-flight gates (read BEFORE the programming session) ---
    bool gate_ok = true;
    if (auto rpm = ecu.engine_rpm(); rpm)
    {
        say("engine rpm: %d\n", *rpm);
        if (*rpm > 200)
        {
            say("REFUSED: the engine is running — ignition ON, engine OFF for a flash\n");
            gate_ok = false;
        }
    }
    else
    {
        say("engine rpm: unreadable (%s) — not blocking, but confirm the engine is off\n", rpm.error().c_str());
    }
    if (auto v = ecu.battery_voltage(); v)
    {
        say("battery: %.2f V\n", *v);
        if (*v < 11.0)
        {
            say("REFUSED: battery %.2f V < 11.0 V — a brown-out mid-erase bricks the ECU; charge it\n", *v);
            gate_ok = false;
        }
    }
    else
    {
        say("battery: unreadable (%s) — not blocking, but confirm it is on a charger\n", v.error().c_str());
    }
    if (const std::string ecu_cal = ecu.ecu_cal_id(); !ecu_cal.empty() && !image_cal.empty())
    {
        say("ECU cal-id: %s\n", ecu_cal.c_str());
        const bool match =
            ecu_cal.find(image_cal) != std::string::npos || image_cal.find(ecu_cal) != std::string::npos;
        if (!match)
        {
            say("%s: ECU cal-id \"%s\" != image cal-id \"%s\" (a wrong-calibration write can brick)\n",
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
        say("\nPre-flight gate(s) failed. Fix the above and retry.\n");
        return 1;
    }
    say("pre-flight: OK\n");

    // --- Final confirmation gate ---
    if (!confirm)
    {
        say("\n*** DESTRUCTIVE: this ERASES and REPROGRAMS the PCM (0x2000..end). ***\n"
                    "Only run on a BENCH/sacrificial PCM with romdrop recovery staged.\n"
                    "Pre-flight passed. Re-run with --write to actually write.\n");
        return 2;
    }

    // --- Write ---
    say("\n=== WRITING via embedded loader — DO NOT interrupt power or the bus ===\n");
    say("If progress pauses during erase, wait for the tool's 60-second timeout; do not press Ctrl-C.\n");
    int last = -1;
    std::string last_stage;
    const auto on_progress = [&](const Progress& p) -> bool
    {
        if (p.total)
        {
            const int pct = static_cast<int>(static_cast<uint64_t>(p.done) * 100 / p.total);
            if (pct != last || p.stage != last_stage)
            {
                last = pct;
                last_stage = p.stage;
                say("\r  %s: %3d%%  (%zu/%zu)", p.stage.c_str(), pct, p.done, p.total);
                std::fflush(stdout);
            }
        }
        return true;
    };
    auto report = ecu.write_rom_via_sbl(image, on_progress, {}, diff_start);
    say("\n");
    if (!report.capture_path.empty())
    {
        say("CAN trace: %s\n", report.capture_path.c_str());
    }
    // Every block the loader had to be sent twice reached it stale (a replayed
    // block, or the previous block's bytes under a fresh counter) somewhere on
    // the path — harmless now, but the count is the health of the adapter.
    for (const std::string& note : report.notes)
    {
        say("note: %s\n", note.c_str());
    }
    if (report.resent_blocks != 0)
    {
        say("%zu block(s) reached the loader stale (the previous block's data) and were re-sent "
            "(the loader rejected each one, nothing was programmed twice). Check the adapter if this recurs.\n",
            report.resent_blocks);
    }

    if (report.ok)
    {
        say("\n*** WRITE ACCEPTED *** (%zu bytes streamed)\n", report.length);
        if (reset)
        {
            say("sending 11 01 reset to reboot into the new firmware...\n");
            if (auto reset_result = ecu.ecu_reset(); !reset_result)
            {
                say("WARNING: automatic reset was not confirmed: %s\n"
                            "The flash was accepted; cycle ignition/power manually before verification.\n",
                            reset_result.error().c_str());
            }
        }
        if (report.needs_power_cycle)
        {
            say("NOT verified in-session (the loader has no read service). Our loader reboots the ECU\n"
                        "itself, but it comes up in the bootloader — cycle the ignition, then read the ROM\n"
                        "back and byte-compare against %s.\n",
                        image_path.c_str());
        }
        say("Verify:  mx5rw read → save the ROM → compare to %s\n", image_path.c_str());
        return 0;
    }
    const std::string why = explain_loader_error(report.error);
    if (report.ecu_may_be_partial)
    {
        say("\n*** WRITE FAILED WITH THE FLASH PARTIALLY WRITTEN ***\n%s\n", report.error.c_str());
        if (!why.empty())
        {
            say("  %s\n", why.c_str());
        }
        // The loader's black box is in PCM RAM and dies with the next power
        // cycle, so read it NOW, before telling the operator what to do next.
        // Nothing here erases or programs.
        say("\n--- post-mortem: asking the PCM what the loader recorded (no flash is touched) ---\n");
        const auto pm = ecu.post_mortem(image);
        say("%s\n", canmatik::mx5::describe_post_mortem(pm, canmatik::mx5::embedded_sbl().size()).c_str());
        if (!pm.capture_path.empty())
        {
            say("post-mortem CAN trace: %s\n", pm.capture_path.c_str());
        }
        say("\nDo NOT power the module normally — reflash/recover (romdrop) before anything else.\n");
        return 4;
    }
    say("\nWrite failed before any erase (recoverable, nothing changed on the ECU): %s\n", report.error.c_str());
    if (!why.empty())
    {
        say("  %s\n", why.c_str());
    }
    return 1;
}
