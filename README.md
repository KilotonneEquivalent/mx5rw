# mx5rw

The Mazda NC (Denso SH7058) **read/write core and CLI** — unlock and read a PCM,
change or reset its SecurityAccess key, and flash it, for an ECU you own.

Extracted from [CANmatik](https://github.com/petrolhead-electronics/canmatik) so
it can be shared as a submodule and eventually built standalone. **This repo is
being populated in stages** (see *Extraction plan* below); until then, the code
lives in CANmatik under `src/mx5/` (core), `src/mx5rw/` (CLI) and `firmware/nc_sbl/`
(the loader).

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
entangled. The decoupling is **done in CANmatik** (each step build-verified, full
suite green); only the physical move remains.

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
4. ⬜ **Move + submodule** *(remaining, mechanical)*. Move here: `src/mx5/{write,
   rom,flash,plan,storage,security,model,readfast}` + `mx5_sdk.h` + `nc_keygen.h`,
   `src/mx5rw/*`, `src/mx5write/{main,standalone}.cpp`, `src/mx5read/{main,attack}`,
   `firmware/nc_sbl/`, `assets/mx5/nc_sbl.bin`, `tools/embed_binary.py`; keep the
   `mx5/`, `mx5rw/` include prefixes so CANmatik's includes don't change. Small
   remaining glue to resolve: `core/paths.h`, `core/result.h`, and the J2534
   `platform/win32/*` the CLI needs (host-provided when built as a submodule;
   vendored for a standalone build). Then in CANmatik replace them with this
   submodule + `add_subdirectory`; the editor (`mx5`) keeps using the core headers
   from here.

## Layout (target)

```
include/ | src/        the mx5rw library (core)
cli/                   the read/write/key CLI
firmware/nc_sbl/       the clean-room SH-2 SBL (sh2eb-elf) + nc_sbl.bin
third_party/cansdk     submodule
CMakeLists.txt
```

## Provenance / safety

Clean-room. No Denso/romdrop bytes are committed or shipped (see CANmatik
`docs/mx5-fztat-api.md` §8). Writing is DESTRUCTIVE and bench-gated behind
`--write`.
