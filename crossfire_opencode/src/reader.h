#pragma once
#include <windows.h>
#include <cstddef>
#include "game.h"

// Resolves crossfire.exe / the shell module, registers the PID with the driver,
// and locates the LTClientShell + ILTDrawPrim globals.
bool game_connect(DWORD pid, GameData* gd);

// Reads one frame: view/projection matrices + the 24 player slots.
bool game_read(DWORD pid, GameData* gd, float head_height);

// On-demand diagnostic: wipes the cached globals and re-runs the full
// resolution (module list, string xrefs, data sweeps). Runs on the worker
// thread; the report is shown under Config > Detailed diagnostics.
void reader_request_scan();
bool reader_scan_busy();
void reader_scan_copy(char* dst, size_t cap);
void reader_run_scan(DWORD pid, GameData* gd);

// True only after the live current-HP getter agrees with both dead and damaged
// player samples; maximum-HP values are never reported as current health.
bool reader_current_hp_verified();
