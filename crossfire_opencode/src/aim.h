#pragma once
#include <windows.h>
#include "game.h"

struct AimResult {
    int  target_slot = -1;
    int  active_hitbox = -1;
    bool firing = false;
    bool key_down = false;
};

// Selects and logs the single input path at startup.  The current Kdrv4
// surface exposes no MouClass IOCTL, so the path is SendInput absolute; a
// SendInput failure is logged loudly and stops further movement.
void aim_input_init();

// Picks a target, moves the mouse and (optionally) holds the fire button.
// Safe to call from the data worker thread.
AimResult aim_run(const GameData& gd, const AimCfg& cfg,
                  float screen_w, float screen_h, float vp_x, float vp_y);

// Releases any mouse button the aimbot still holds.
void aim_release();

// Telemetry only: cumulative number of successfully injected input events.
ULONGLONG aim_sendinput_total();
