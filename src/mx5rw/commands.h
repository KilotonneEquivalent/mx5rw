#pragma once

// Subcommand entry points for the unified mx5rw CLI. Each is the former standalone
// main of its tool, callable with a shifted argv (parsing starts at argv[1]).

int cmd_read(int argc, char** argv);  // src/mx5read/attack.cpp — unlock + download the ROM
int cmd_write(int argc, char** argv); // src/mx5write/main.cpp   — write / probe / erase / verify
int cmd_key(int argc, char** argv);   // src/mx5rw/keycmd.cpp    — set / reset / show the SecurityAccess key
