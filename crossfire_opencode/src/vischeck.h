#pragma once
#include <windows.h>
#include <stdint.h>
#include "game.h"

// This is only a camera-frustum test (in front of the eye plane and within NDC
// x/y bounds). It does not test walls, BSP/PVS, or line of sight.
bool vis_camera_frustum(const Player& player, const CameraState& camera);

// Call after game_read(). When disabled, players remain unfiltered.
// fn_va/iface_va from features (0 = use frustum only).
void vis_update(DWORD pid, GameData* gd, bool enabled,
                uint64_t fn_va = 0, uint64_t iface_va = 0);

// True if the last APC query for this slot timed out or failed.
// Only meaningful when fn_va was non-zero at vis_update time.
bool vis_apc_err(int slot);
