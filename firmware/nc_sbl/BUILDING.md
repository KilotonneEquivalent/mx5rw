# Building the loader

The loader is SH-2E, big-endian, freestanding. Windows has no such compiler, so
the toolchain is built once under WSL and `build.sh` is run from there.

If you already have `~/x-tools/miatacc/bin/sh2eb-elf-gcc`, skip to
[Building the loader](#building-the-loader-1).

## The toolchain

`miatacc` is just the local name of a plain GNU cross toolchain for
`sh2eb-elf` — stock binutils and GCC, nothing patched and nothing to fetch from
anywhere but the GNU mirrors. It is binutils plus a C compiler and `libgcc`, and
nothing else: the loader is built `-nostdlib -nostartfiles` and links only
`-lgcc`, so **no libc is needed** and
none is installed. newlib appears in the GCC configure line only as
`--with-newlib --without-headers`, which tells GCC not to expect a hosted libc
so that `libgcc` can be built at all.

What the shipped toolchain was built from:

| | |
|---|---|
| target | `sh2eb-elf` (SH-2, big-endian, bare metal) |
| binutils | 2.45 |
| GCC | 15.2.0, C only |
| multilibs | `m2`, `m2e` — `build.sh` uses `-m2e -mb`, so the `m2e` one |
| prefix | `~/x-tools/miatacc` |
| built on | Debian 13 (trixie) under WSL |

Nothing about the loader depends on those choices beyond `sh2eb-elf` itself and
the `m2e` multilib; any binutils and GCC new enough to build them will do.

### Prerequisites

```
sudo apt update
sudo apt install build-essential bison flex texinfo wget xz-utils
```

### Build it

Build in the Linux filesystem, not under `/mnt/...`. A cross-GCC build is tens
of thousands of small file operations, and across the Windows filesystem
boundary it is several times slower.

```
mkdir -p ~/src/miatacc/src && cd ~/src/miatacc/src

wget https://ftp.gnu.org/gnu/binutils/binutils-2.45.tar.xz
wget https://ftp.gnu.org/gnu/gcc/gcc-15.2.0/gcc-15.2.0.tar.xz
tar xf binutils-2.45.tar.xz
tar xf gcc-15.2.0.tar.xz

# GMP, MPFR, MPC and ISL, unpacked into the GCC tree so it builds them itself.
cd gcc-15.2.0 && ./contrib/download_prerequisites && cd ..
```

Everything below installs into `~/x-tools/miatacc`, which is where `build.sh`
looks. Nothing is written outside your home directory and nothing needs `sudo`.

```
export PREFIX="$HOME/x-tools/miatacc"
export TARGET=sh2eb-elf
export PATH="$PREFIX/bin:$PATH"          # the GCC stage needs the new binutils
```

The shipped toolchain also carries a name and a bug-report address, which is
where `miatacc` in `sh2eb-elf-gcc --version` comes from. Both are cosmetic —
they change strings, not code — so set them to whatever you like, or leave the
two `--with-pkgversion` / `--with-bugurl` flags out of the commands below
entirely and get a stock `sh2eb-elf-gcc (GCC) 15.2.0` instead.

```
export PKGVERSION="miatacc (SH-2E for the Mazda MX-5 NC)"
export BUGURL="https://example.invalid/your-toolchain"
```

**binutils** — assembler, linker, objcopy:

```
mkdir -p ~/src/miatacc/build/binutils && cd ~/src/miatacc/build/binutils
../../src/binutils-2.45/configure \
    --target="$TARGET" --prefix="$PREFIX" \
    --with-pkgversion="$PKGVERSION" --with-bugurl="$BUGURL" \
    --disable-nls --disable-werror
make -j"$(nproc)"
make install
```

**GCC** — the compiler and `libgcc`, nothing else:

```
mkdir -p ~/src/miatacc/build/gcc && cd ~/src/miatacc/build/gcc
../../src/gcc-15.2.0/configure \
    --target="$TARGET" --prefix="$PREFIX" \
    --with-pkgversion="$PKGVERSION" --with-bugurl="$BUGURL" \
    --enable-languages=c \
    --with-newlib --without-headers \
    --with-multilib-list=m2,m2e --with-endian=big \
    --disable-nls --disable-shared --disable-threads \
    --disable-libssp --disable-libgomp --disable-libquadmath --disable-libatomic \
    --disable-werror
make -j"$(nproc)" all-gcc
make -j"$(nproc)" all-target-libgcc
make install-gcc
make install-target-libgcc
```

`all-gcc` and `all-target-libgcc` are the point: a plain `make` would try to
build a full hosted toolchain and fail on the missing libc. Expect roughly
20–40 minutes for GCC on 8 cores.

### Check it

```
export PATH="$HOME/x-tools/miatacc/bin:$PATH"
sh2eb-elf-gcc --version          # 15.2.0
sh2eb-elf-gcc -dumpmachine       # sh2eb-elf
```

`libgcc.a` should exist for both multilibs; the loader uses the `m2e` one:

```
find "$HOME/x-tools/miatacc/lib/gcc" -name libgcc.a
```

## The simulator (optional, for `simcheck.sh`)

`simcheck.sh` runs the loader in an SH-2 simulator to prove it does not fault
before reaching its main loop. That simulator is **not** part of miatacc: it is
the SH target simulator out of GDB, built on its own. Without it `simcheck.sh`
prints `SKIP: no sh-elf sim 'run' found` and stops — `build.sh` is unaffected.

GDB is configured here only to get `sim/sh/run`; the debugger itself is
disabled, so this is a much smaller build than it looks.

```
mkdir -p ~/shsim-build && cd ~/shsim-build
wget https://ftp.gnu.org/gnu/gdb/gdb-14.2.tar.xz
tar xf gdb-14.2.tar.xz

mkdir -p b14 && cd b14
../gdb-14.2/configure --target=sh-elf \
    --enable-sim --disable-gdb --disable-tui --disable-gdbserver \
    CFLAGS="-std=gnu11 -w" CXXFLAGS="-w"
make -j"$(nproc)" all-sim
```

That leaves the binary at `~/shsim-build/b14/sim/sh/run`, which is one of the
paths `simcheck.sh` looks in. Anywhere else, point it there:

```
export SH_SIM_RUN=/path/to/run
```

## Building the loader

```
export PATH="$HOME/x-tools/miatacc/bin:$PATH"
cd /mnt/e/.../mx5rw/firmware/nc_sbl
bash build.sh
bash simcheck.sh
```

`build.sh` fails if the entry point is not at offset 0 of the blob, or if the
image reaches `0x1540` — the host stamps the `*SBL_END` marker there, and an
image that overlaps it is refused by the PCM. `simcheck.sh` runs the `-DSBL_SIM`
variant, which `build.sh` also emits: the same code linked low with its MMIO
redirected to memory the simulator maps (see `io.h` and `sbl_sim.ld`). It proves
the loader's control flow does not fault; the hardware-only steps — the FWE
wait, the flash routines, the CAN mailbox — are the bench's job.

Copy the result to `assets/nc_sbl.bin` to embed it in the host tool:

```
cp nc_sbl.bin ../../assets/nc_sbl.bin
```

Set `SH_GNU_PREFIX` if your toolchain is not `sh2eb-elf-`:

```
SH_GNU_PREFIX=sh-elf- bash build.sh
```
