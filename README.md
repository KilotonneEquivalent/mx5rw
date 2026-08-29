# mx5rw

The Mazda NC (Denso SH7058) **read/write core and CLI** — unlock and read a PCM,
change or reset its SecurityAccess key, and flash it, for an ECU you own.

Extracted from [CANmatik](https://github.com/petrolhead-electronics/canmatik) so
it can be shared as a submodule and built on its own. CANmatik consumes this repo
via `add_subdirectory(mx5rw)`; the same `CMakeLists.txt` also builds standalone.

## Build

```
git clone --recursive <this repo>          # brings the cansdk submodule
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Standalone this builds the **`mx5rw` library** (portable, cansdk-only). The **CLI**
needs a J2534 platform provider, which is host-specific: under CANmatik it is picked
up automatically (`canmatik_platform`); on its own, point `MX5RW_PLATFORM_TARGET` at
your J2534 provider library and the CLI is built too.

## What it is

- **`mx5rw` library** — the read/write core: the SecurityAccess seed→key
  (`mx5_security`, `nc_keygen`), ROM identify/checksum (`mx5_rom`), the F-ZTAT
  flash driver and plan (`mx5_flash`, `mx5_plan`), the SBL writer (`mx5_write`),
  storage/model, and the embedded clean-room secondary bootloader
  (`firmware/nc_sbl` → `nc_sbl.bin`). Depends only on
  [cansdk](https://github.com/petrolhead-electronics/can-sdk).
- **`mx5rw` CLI** — one tool for the full cycle:
  ```
  mx5rw read [out] [--key S]                     unlock + download
  mx5rw write --image R --sbl L [--probe|--erase|--diff C] [--write]
  mx5rw show-key  --image R                       show the key secret
  mx5rw set-key   --image R [--salt S|--lfsr H] --out O
  mx5rw reset-key --image R --out O
  ```

## Extraction plan / status

cansdk extracted trivially (zero reverse deps, standalone CMake). mx5rw is more
entangled, so the decoupling landed in CANmatik first (each step build-verified,
full suite green) and the physical move followed. **All four steps are done.**

1. ✅ **Foundation glue → cansdk** *(CANmatik `0a3aa9b`)*. The core included
   CANmatik's `core/result.h` / `transport/channel.h` shims (thin wrappers over
   cansdk). It now uses a local `mx5/mx5_sdk.h` bridge instead, so it depends only
   on cansdk. That bridge travels here.
2. ✅ **Session → mx5rw core** *(CANmatik `8592e5a`)*. `Mx5Session`,
   `CapturingChannel`, `progress` moved from `mx5studio` into the mx5rw library
   (`src/mx5rw/`). `mx5studio` now gets the session transitively; the GUI is
   unchanged.
3. ✅ **Transport host-injected**. The mx5rw library depends only on the abstract
   `IDeviceProvider`; the concrete J2534 provider is wired in by the CLIs
   (`canmatik_platform`), not the core.
4. ✅ **Move + submodule** *(CANmatik `21a5fb3`)*. Moved here: `src/mx5/{write,rom,
   flash,plan,storage,security,model,readfast}` + `mx5_sdk.h` + `nc_keygen.h`,
   `src/mx5rw/*`, `src/mx5write/{main,standalone}.cpp`, `src/mx5read/{main,attack}`,
   `firmware/nc_sbl/`, `nc_sbl.bin` — the `mx5/` / `mx5rw/` include prefixes kept, so
   CANmatik's includes are unchanged. CANmatik builds these from the submodule tree
   (its `MX5RW_DIR`); the editor (`mx5`) still gets the core headers from here. The
   `core/` + `transport/` glue and the J2534 `platform/win32/*` the CLIs need stay
   host-provided by CANmatik (via its `src/` on the include path). Full build (GUI +
   mx5rw/mx5read/mx5write CLIs + tests) green; suite 37,360 assertions / 491 cases.

## Layout

```
src/mx5/               the read/write core (+ mx5_sdk bridge, nc_keygen)
src/mx5rw/             the ECU session + unified read/write/key CLI
src/mx5read/           the unlock + ROM-read CLI
src/mx5write/          the bench write CLI (cmd_write + standalone entry)
firmware/nc_sbl/       the clean-room SH-2 SBL (sh2eb-elf) + build.sh
assets/nc_sbl.bin      the pre-built loader blob
```

Consumed by CANmatik today (it provides cansdk, the J2534 platform, and the small
`core/`+`transport/` glue). A standalone `CMakeLists.txt` + vendored cansdk/platform
for building this repo on its own is a future nicety, not needed for the submodule.

## Provenance / safety

Clean-room. No Denso/romdrop bytes are committed or shipped (see CANmatik
`docs/mx5-fztat-api.md` §8). Writing is DESTRUCTIVE and bench-gated behind
`--write`.
