// Read-only probe: find the live skeleton storage and a real per-player HP field.
//
// Part A — getter table with per-player vtable resolution:
//   every CPlayerInfo3rd vtable has its own displacement for the same logical
//   getter, so each player's slot N displacement is decoded from *that player's*
//   vtable. A current-HP getter must read 0 on dead players and 1..100 on live
//   ones; the table shows every int/byte getter side by side.
//
// Part B — coordinate scan:
//   reads CCharacterFX and the LTObject, then looks for float triples that sit
//   on the player (|dx|,|dz| < 150, y between feet-100 and head+100). Joint
//   positions stored inline show up as a run of hits; pointer-followed blocks
//   are scanned the same way.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <cmath>
#include "drv.h"
#include "game.h"
#include "reader.h"

static uint32_t rd32(const void* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int32_t  rdi32(const void* p) { int32_t v; memcpy(&v, p, 4); return v; }
static float    rdf32(const void* p) { float v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const void* p) { uint64_t v; memcpy(&v, p, 8); return v; }

static const uint32_t CHUNK = 0x0FC0;   // KDRV_MAX_READ

static bool rd(DWORD pid, uint64_t a, void* dst, uint32_t n)
{
    return drv_read(pid, a, dst, n);
}

static bool read_chunked(DWORD pid, uint64_t base, uint8_t* dst, uint32_t n)
{
    for (uint32_t done = 0; done < n; ) {
        const uint32_t part = (n - done > CHUNK) ? CHUNK : (n - done);
        if (!drv_read(pid, base + done, dst + done, part)) return false;
        done += part;
    }
    return true;
}

static char decode_getter(const uint8_t* c, int32_t* disp)
{
    if (c[0] == 0x48 && c[1] == 0x8B && c[2] == 0x81) { *disp = rdi32(c + 3); return 'q'; }
    if (c[0] == 0x8B && c[1] == 0x81) { *disp = rdi32(c + 2); return 'd'; }
    if (c[0] == 0x8B && c[1] == 0x41) { *disp = (int8_t)c[2]; return 'd'; }
    if (c[0] == 0x48 && c[1] == 0x8B && c[2] == 0x41) { *disp = (int8_t)c[3]; return 'q'; }
    if (c[0] == 0x0F && c[1] == 0xB6 && c[2] == 0x81) { *disp = rdi32(c + 3); return 'b'; }
    if (c[0] == 0x0F && c[1] == 0xB6 && c[2] == 0x41) { *disp = (int8_t)c[3]; return 'b'; }
    if (c[0] == 0x0F && c[1] == 0xB7 && c[2] == 0x81) { *disp = rdi32(c + 3); return 'w'; }
    if (c[0] == 0x48 && c[1] == 0x8D && c[2] == 0x81) { *disp = rdi32(c + 3); return 'l'; }
    if (c[0] == 0x48 && c[1] == 0x8D && c[2] == 0x41) { *disp = (int8_t)c[3]; return 'l'; }
    return 0;
}

// A float triple that sits on the player's body.
static bool on_body(float x, float y, float z, const Player& p)
{
    if (!isfinite(x) || !isfinite(y) || !isfinite(z)) return false;
    if (fabsf(x) < 0.01f && fabsf(y) < 0.01f && fabsf(z) < 0.01f) return false;
    if (fabsf(x - p.pos.x) > 150.0f) return false;
    if (fabsf(z - p.pos.z) > 150.0f) return false;
    if (y < p.feet.y - 100.0f || y > p.head.y + 100.0f) return false;
    return true;
}

static void scan_block(const char* tag, const uint8_t* buf, uint32_t n,
                       const Player& p, int limit)
{
    int hits = 0;
    for (uint32_t off = 0; off + 12 <= n; off += 4) {
        const float x = rdf32(buf + off);
        const float y = rdf32(buf + off + 4);
        const float z = rdf32(buf + off + 8);
        if (!on_body(x, y, z, p)) continue;
        printf("    %s+0x%04X  (%9.2f,%9.2f,%9.2f)\n", tag, off, x, y, z);
        if (++hits >= limit) { printf("    ... more\n"); break; }
    }
}

int main(int argc, char** argv)
{
    if (argc > 2 && argv[2] && argv[2][0]) (void)freopen(argv[2], "w", stdout);
    setvbuf(stdout, nullptr, _IONBF, 0);

    if (!drv_open()) { printf("driver open failed\n"); return 1; }
    DWORD pid = (argc > 1) ? (DWORD)strtoul(argv[1], nullptr, 0) : drv_find_pid();
    if (!pid) { printf("crossfire not found\n"); return 1; }
    if (!drv_register_pid(pid)) { printf("register failed\n"); return 1; }

    static GameData gd;
    if (!game_connect(pid, &gd)) { printf("game_connect failed\n"); return 1; }

    // Optional third argument: seconds to wait for a live match. Lets the probe
    // be started from the lobby and then read after the match begins.
    int wait_s = (argc > 3) ? atoi(argv[3]) : 0;
    for (int t = 0; ; ++t) {
        game_read(pid, &gd, 72.0f);
        if (gd.in_game) break;
        if ((t % 5) == 0)
            printf("wait %4ds  in_game=%d count=%d cam=%d profile=%d map='%s'\n",
                   t, gd.in_game, gd.count, gd.camera_ok, gd.profile, gd.map_name);
        if (t >= wait_s) {
            printf("in_game=0 after %d s, aborting\n", t);
            return 1;
        }
        Sleep(1000);
    }
    printf("in_game=%d count=%d local_slot=%d (waited %ds)\n",
           gd.in_game, gd.count, gd.local_slot, wait_s);

    // ------------------------------------------------------- A. getter table
    for (int i = 0; i < gd.count; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid) continue;
        uint64_t vt = 0;
        rd(pid, p.addr, &vt, 8);
        printf("player slot=%2d local=%d dead=%d hp=%3d vt=0x%llX pos=(%.0f,%.0f,%.0f)\n",
               p.slot, p.is_local, p.dead, p.health, (unsigned long long)vt,
               p.pos.x, p.pos.y, p.pos.z);
    }

    printf("\n--- getter table (per-player vtable displacement) ---\n");
    for (int slot = 0; slot < 130; ++slot) {
        char line[512];
        int used = snprintf(line, sizeof(line), "slot %3d:", slot);
        bool any = false;
        char kinds[8]{};
        int nk = 0;
        for (int i = 0; i < gd.count; ++i) {
            const Player& p = gd.players[i];
            if (!p.valid) continue;
            uint64_t vt = 0, fn = 0;
            if (!rd(pid, p.addr, &vt, 8)) continue;
            if (!rd(pid, vt + (uint64_t)slot * 8, &fn, 8)) continue;
            if (fn < 0x10000) continue;
            uint8_t code[12]{};
            if (!rd(pid, fn, code, sizeof(code))) continue;
            int32_t disp = 0;
            const char kind = decode_getter(code, &disp);
            if (kind != 'd' && kind != 'b' && kind != 'w') continue;
            int32_t v = -99999;
            if (kind == 'd') { if (!rd(pid, p.addr + disp, &v, 4)) v = -99999; }
            else if (kind == 'b') { uint8_t b = 0; if (!rd(pid, p.addr + disp, &b, 1)) b = 0xEE; v = b; }
            else { uint16_t w = 0; if (!rd(pid, p.addr + disp, &w, 2)) w = 0xEEEE; v = w; }
            if (nk < 8) kinds[nk++] = kind;
            used += snprintf(line + used, sizeof(line) - used, "  %c%05X=%d%s",
                             kind, (unsigned)disp, v, p.dead ? "d" : "");
            any = true;
        }
        if (any) {
            line[used] = 0;
            // keep the table readable: only slots whose values are small ints
            printf("%s\n", line);
        }
    }

    // ---------------------------------------------------- B. coordinate scan
    int shown = 0;
    for (int i = 0; i < gd.count && shown < 2; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid || p.is_local || p.dead) continue;
        ++shown;
        printf("\n=== coord scan slot %d fx=0x%llX obj=0x%llX pos=(%.1f,%.1f,%.1f) "
               "feet.y=%.1f head.y=%.1f ===\n",
               p.slot, (unsigned long long)p.fx, (unsigned long long)p.obj,
               p.pos.x, p.pos.y, p.pos.z, p.feet.y, p.head.y);

        static uint8_t buf[0x4000];
        if (p.fx) {
            memset(buf, 0, sizeof(buf));
            if (read_chunked(pid, p.fx, buf, 0x3000)) {
                printf("  charfx inline hits:\n");
                scan_block("fx", buf, 0x3000, p, 80);
            }
            printf("  charfx pointer follow:\n");
            for (uint32_t off = 0; off + 8 <= 0x2000; off += 8) {
                const uint64_t ptr = rd64(buf + off);
                if (ptr < 0x10000 || ptr > 0x7FFFFFFFFFFFULL || (ptr & 7)) continue;
                uint8_t t[0x100]{};
                if (!drv_read(pid, ptr, t, sizeof(t))) continue;
                for (uint32_t o = 0; o + 12 <= sizeof(t); o += 4) {
                    if (on_body(rdf32(t + o), rdf32(t + o + 4), rdf32(t + o + 8), p)) {
                        printf("    fx+0x%04X -> 0x%llX  body float3 at +0x%02X\n",
                               off, (unsigned long long)ptr, o);
                        break;
                    }
                }
            }
        }
        if (p.obj) {
            memset(buf, 0, sizeof(buf));
            if (read_chunked(pid, p.obj, buf, 0x3000)) {
                printf("  obj inline hits:\n");
                scan_block("obj", buf, 0x3000, p, 80);
            }
        }
    }

    drv_close();
    return 0;
}
