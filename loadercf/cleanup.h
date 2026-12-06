#pragma once
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <stdint.h>

// Phase result per-item
struct CleanupItem {
    const char* name;
    const char* detail;
    bool ok;
    DWORD error;
};

#define CLEANUP_MAX_ITEMS 64

struct CleanupResult {
    CleanupItem items[CLEANUP_MAX_ITEMS];
    int count;
    bool reboot_needed;
};

// Options from the confirmation dialog checkboxes
struct CleanupOpts {
    bool phase_c;           // VSS shadow copy cleanup (default on)
    bool phase_d;           // boot-time cleanup (default on)
    bool opt_minidumps;     // optional: delete minidumps
    bool opt_shimcache;     // optional: AppCompatCache
    bool opt_setupapi;      // optional: setupapi.dev.log
    bool opt_shadows;       // optional: delete all shadow copies
    bool opt_pagefile;      // optional: pagefile + hiberfil
    bool opt_usn;           // optional: fsutil usn deletejournal
};

// Called from the loader before spawning helper
void cleanup_stop_overlay_and_service(HANDLE overlay_proc, HANDLE overlay_stop_event);

// --cleanup <parent_pid> entry point (runs in helper process from %TEMP%)
int cleanup_helper_main(DWORD parent_pid, const CleanupOpts& opts);

// --system entry point (runs as SYSTEM via schtasks, Phase B only)
int cleanup_system_main(const wchar_t* opts_file);

// Phase implementations (also callable individually for testing)
void cleanup_phase_a(CleanupResult& result, const wchar_t* loader_dir);
void cleanup_phase_b(CleanupResult& result);
void cleanup_phase_c(CleanupResult& result, const CleanupOpts& opts);
void cleanup_phase_d(CleanupResult& result, const CleanupOpts& opts,
                     const wchar_t* loader_dir, const wchar_t* loader_exe);

// Serialization for passing opts to SYSTEM task
bool cleanup_opts_save(const CleanupOpts& opts, const wchar_t* path);
bool cleanup_opts_load(CleanupOpts& opts, const wchar_t* path);

// Verification (returns items that are still present)
void cleanup_verify(CleanupResult& result);
