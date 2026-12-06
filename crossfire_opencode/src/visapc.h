#pragma once
#include <windows.h>
#include <stdint.h>

// Initialize: open device handle. Call once at overlay startup.
void visapc_open();

// True when the device handle is valid (driver connected).
bool visapc_ok();

// Query IntersectSegment via kernel APC.
// Returns: 1 = visible, 0 = occluded, -1 = error (timeout / fn_va=0 / driver unavailable).
// from/to: world-space floats. fn_va, iface_va, pid: from features + gamedata.
int visapc_query(DWORD pid, const float from[3], const float to[3],
                 uint64_t fn_va, uint64_t iface_va);

void visapc_close();
