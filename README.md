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

## Extraction plan

cansdk extracted trivially (zero reverse deps, standalone CMake). mx5rw is more
entangled; the clean sequence is:

1. **Foundation glue → cansdk.** The core includes `core/result.h`,
   `core/sdk_compat.h`, `transport/channel.h` — all thin shims over cansdk
   (`Result`, `IChannel` already live there). Point the core at `<cansdk/...>`
   directly (or vendor the tiny `sdk_compat` bridge) so mx5rw needs only cansdk.
2. **Session → mx5rw core.** The CLI's `write` uses `Mx5Session`, today in
   `mx5studio`. It is decoupled from the editor already (logging is a `LogFn`
   callback; `Severity`/`Progress` are one header) — move `session`,
   `capturing_channel`, `progress` into the mx5rw core. `mx5studio` then consumes
   the session from mx5rw (it already links the core).
3. **Transport.** The CLI needs a J2534 `IDeviceProvider`. Keep it host-injected
   (CANmatik provides `canmatik_platform`) for the submodule build; a standalone
   build vendors its own transport.
4. **Move + submodule.** Move `src/mx5/{write,rom,flash,plan,storage,security,
   model,readfast}`, `nc_keygen.h`, `src/mx5rw/*`, `firmware/nc_sbl/`,
   `assets/mx5/nc_sbl.bin` here with a CMake building `mx5rw` (lib) + `mx5rw_cli`;
   in CANmatik replace them with this submodule at a stable path and
   `add_subdirectory` it. CANmatik's editor (`mx5`) keeps using the core headers
   from the submodule.

Steps 1–2 are each a focused, build-verified refactor; 4 is mechanical once they
land.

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
