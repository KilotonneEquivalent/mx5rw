#pragma once

// The online read for mx5read, implemented in attack.cpp (Windows/J2534). Returns
// a process exit code: 0 = success, 3 = ECU lockout hit (power-cycle and retry),
// other non-zero = not found / error.

// Connect, unlock, and download the whole ROM (with progress) to a file.
//
// By default it tries the two KNOWN NC salts in turn — "MazdA" (stock) then
// "EpSMZ" (MazdaEdit/Epifan) — and reads on the first that unlocks. Pass
// --key <SECRET> to substitute your own salt for those two (e.g. an ECU a shop
// re-locked with a changed secret).
int cmd_read(int argc, char** argv);
