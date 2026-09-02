#!/usr/bin/env bash
# Build the NC SBL to a raw binary with the miatacc SH-2E toolchain, plus a
# `-DSBL_SIM` variant linked low for headless simulator validation.
# Run inside WSL where miatacc lives:
#   PATH="$HOME/x-tools/miatacc/bin:$PATH" bash firmware/nc_sbl/build.sh
set -eu
DIR="$(cd "$(dirname "$0")" && pwd)"
PFX="${SH_GNU_PREFIX:-sh2eb-elf-}"
GCC="${PFX}gcc"; OBJCOPY="${PFX}objcopy"; OBJDUMP="${PFX}objdump"
command -v "$GCC" >/dev/null 2>&1 || { echo "SKIP: $GCC not found (add miatacc to PATH or set SH_GNU_PREFIX)"; exit 2; }

OUT="${1:-$DIR/nc_sbl.bin}"
ELF="$DIR/nc_sbl.elf"
SIM_ELF="$DIR/nc_sbl_sim.elf"
SRC=("$DIR/start.S" "$DIR/vectors.S" "$DIR/sbl.c" "$DIR/flash.c" "$DIR/flash_map.c" "$DIR/blackbox.c")

# -Os, not -O2: the loader must fit below the host-placed *SBL_END marker at
# upload offset 0x1540 (5440 bytes) and -O2 overran it once the block checksum
# went in. Nothing here is cycle-timed (MMIO is volatile, the FWE wait is a
# coarse poll count), so size wins.
CF="-m2e -mb -Os -ffreestanding -fno-builtin -nostdlib -nostartfiles -Wall -Wextra"
# The blob is one RAM-resident image (code+data), so the LOAD segment is
# intentionally RWX — silence ld's hardening warning.
LDF="-Wl,--no-warn-rwx-segments"

# --- real: linked at 0xFFFF8000, entry MUST be offset 0 -----------------------
"$GCC" $CF -T "$DIR/sbl.ld" "${SRC[@]}" $LDF -lgcc -o "$ELF"
"$OBJCOPY" -O binary "$ELF" "$OUT"

# --- sim: same code linked low, MMIO redirected (io.h IO()), for sh-elf sim ---
"$GCC" $CF -DSBL_SIM -T "$DIR/sbl_sim.ld" "${SRC[@]}" $LDF -lgcc -o "$SIM_ELF"

size=$(stat -c%s "$OUT")
entry=$("$OBJDUMP" -f "$ELF" | sed -n 's/.*start address //p')
first=$("$OBJDUMP" -d "$ELF" | grep -m1 '<_start>:' | awk '{print "0x"$1}')
echo "built $OUT ($size bytes); ELF entry=$entry, _start@=$first"
echo "built $SIM_ELF (sim variant, linked low)"
[ "$entry" = "0xffff8000" ] && [ "$first" = "0xffff8000" ] \
	&& echo "PASS  entry == _start == 0xffff8000 (offset 0 of the blob)" \
	|| { echo "FAIL  entry/_start not at 0xffff8000"; exit 1; }
[ "$size" -le $((0x1540)) ] \
	&& echo "PASS  loader fits below the reserved marker at upload offset 0x1540" \
	|| { echo "FAIL  loader is $size bytes and overlaps the marker reserved at upload offset 0x1540"; exit 1; }
