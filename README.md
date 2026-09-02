# mx5rw

The Mazda NC (Denso SH7058) **read/write core and CLI** — unlock and read a PCM,
change or reset its SecurityAccess key, and flash it, for an ECU you own.

Knowns MazdaEdit key by default

## Build

```
git clone --recursive <this repo>          # brings the cansdk and tinylog (CLI session log) submodules
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Standalone this builds the **`mx5rw` library** (portable, cansdk-only). The **CLI**
needs a J2534 platform provider, which is host-specific: under CANmatik it is picked
up automatically (`canmatik_platform`); on its own, point `MX5RW_PLATFORM_TARGET` at
your J2534 provider library and the CLI is built too.

## What it is

- **`mx5rw` CLI** — one tool for the full cycle:
  ```
  mx5rw read [out] [--key S]                     unlock + download
  mx5rw write --image R [--diff C] [--write]
  mx5rw write --image R --postmortem              after a failed write, before any power cycle:
                                                  read the loader's black box (docs/postmortem.md)
  mx5rw show-key  --image R                       show the key secret
  mx5rw set-key   --image R [--salt S|--lfsr H] --out O
  mx5rw reset-key --image R --out O
  ```
  `read` and `write` also write everything they print to `mx5rw-<cmd>-<stamp>.log`
  in the working directory (TinyLog), beside the `flash-*.asc` CAN traces — a bench
  failure comes with its own transcript.
