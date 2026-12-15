#!/usr/bin/env bash
# simcheck.sh — headless validation of the SBL's code in an SH-2 simulator.
#
# The real loader lives at 0xFFFF8000 (SH7058 on-chip P4), which the generic GNU
# SH sim cannot serve as RAM. build.sh also emits a `-DSBL_SIM` variant linked
# low with io.h's MMIO redirected (see io.h / sbl_sim.ld); this script runs THAT
# in the sim and reports whether the loader executes without faulting.
#
# It validates control flow only — not the real F-ZTAT flash or HCAN, which the
# sim does not model (those belong to the bench). A clean run (the loader reaches
# its poll loop and keeps running) is a PASS; a bus/illegal error is a FAIL.
#
# Requires an sh-elf GNU simulator `run`. Point SH_SIM_RUN at it, or it searches
# common build locations. Build one with:
#   ./configure --target=sh-elf --enable-sim --disable-gdb CFLAGS="-std=gnu11 -w"
#   make all-sim    # -> sim/sh/run
#
# Usage (in WSL, miatacc on PATH):
#   PATH="$HOME/x-tools/miatacc/bin:$PATH" bash firmware/nc_sbl/simcheck.sh
set -u
DIR="$(cd "$(dirname "$0")" && pwd)"

RUN="${SH_SIM_RUN:-}"
if [ -z "$RUN" ]; then
	for c in "$HOME/x-tools/sh-sim/bin/sh-elf-run" "$HOME"/shsim-build/*/sim/sh/run; do
		[ -x "$c" ] && RUN="$c" && break
	done
fi
[ -x "${RUN:-}" ] || { echo "SKIP: no sh-elf sim 'run' found (set SH_SIM_RUN)"; exit 2; }

bash "$DIR/build.sh" >/dev/null || { echo "FAIL: build"; exit 1; }
SIM_ELF="$DIR/nc_sbl_sim.elf"

# Low RAM window (code 0x1000 + stack) and the MMIO scratch (io.h IO() -> 0x30000).
OUT=$(timeout 3 "$RUN" \
	--memory-region=0x00000000,0x10000 \
	--memory-region=0x00030000,0x10000 \
	"$SIM_ELF" 2>&1)
rc=$?

if echo "$OUT" | grep -qiE "bus error|illegal|abort|signal (4|10|11)"; then
	echo "FAIL: loader faulted in the sim:"
	echo "$OUT" | head -5
	exit 1
fi
# 124 = timeout (still looping clean); some sims exit 0 on a modelled halt.
if [ "$rc" = 124 ] || [ "$rc" = 0 ]; then
	echo "PASS: loader runs clean in the SH-2 sim (no fault; reached its loop)."
	exit 0
fi
echo "INCONCLUSIVE (exit $rc):"
echo "$OUT" | head -5
exit 1
