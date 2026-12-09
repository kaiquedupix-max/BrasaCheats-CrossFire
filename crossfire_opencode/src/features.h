#pragma once
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

// Runtime-flippable feature flags loaded from features.json every 500ms.
// Conservative defaults keep unverified features disabled when no config exists.
// Set any flag to false to disable that subsystem.
enum class HandleMode { None, Query, VmRead };

struct Features {
    bool esp_enabled;        // draw ESP at all
    bool skeleton_enabled;   // runtime kill switch for the verified BR named-node rig
    bool aimbot_enabled;     // run aimbot (SendInput)
    bool triggerbot_enabled; // run triggerbot (auto-fire)
    bool overlay_visible;    // permit the overlay window to be shown
    int  esp_hz;             // maximum game-data refresh rate
    HandleMode handle_mode;  // process-handle test mode
    char test_cell[8];       // bisection cell label, e.g. "A"
    bool menu_auto_open;     // open menu automatically on game attach
    bool esp_visible_only;   // legacy key; filters by the current Player::visible classifier
    bool aim_visible_only;   // legacy key; filters by the current Player::visible classifier
    bool visibility_enabled; // enables geometric camera filtering; never wall occlusion
    bool     debug_hud;          // show extended debug counters on screen
    bool     capture_exclude;    // exclude overlay from screen capture (WDA_EXCLUDEFROMCAPTURE)
    uint64_t is_fn_rva;          // IntersectSegment RVA in crossfire.exe (0=APC disabled)
    uint64_t is_iface_rva;       // ILTPhysics g_pLTBase absolute VA (0=APC disabled)
};

const char* features_handle_mode_name(HandleMode mode);
DWORD features_handle_mode_rights(HandleMode mode);

// Parse features.json from the current working directory.
// Returns conservative defaults if the file is missing or malformed.
Features features_load();
bool features_save_esp_hz(int hz);

// Call from the data worker or render loop every 500ms.
// Reloads features.json and writes the result into *out.
void features_poll(Features* out);
